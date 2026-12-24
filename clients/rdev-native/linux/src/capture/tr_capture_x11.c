#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * X11 capture: MIT-SHM XShmGetImage of the selected RandR monitor, driven by
 * DAMAGE (plus a slow safety refresh), with the cursor composited from
 * XFixesGetCursorImage when requested. Frames are XRGB8888 in shared memory.
 */

#include "tr_capture_internal.h"

#ifdef TAILREMOTE_HAS_X11

#include <errno.h>
#include <poll.h>
#include <unistd.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/dpms.h>

#include "x11/tr_x11.h"

typedef struct {
    Display *dpy;
    Window root;
    XImage *img;
    XShmSegmentInfo shm;
    bool use_shm;
    tr_x11_monitor_t mon;
    Damage damage;
    int damage_ev;
    bool have_fixes;
} xstate_t;

static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void free_image(xstate_t *st) {
    if (!st->img) return;
    if (st->use_shm) {
        XShmDetach(st->dpy, &st->shm);
        XSync(st->dpy, False);
        st->img->data = NULL;
        XDestroyImage(st->img);
        shmdt(st->shm.shmaddr);
    } else {
        XDestroyImage(st->img);
    }
    st->img = NULL;
}

static bool alloc_image(xstate_t *st) {
    int scr = DefaultScreen(st->dpy);
    Visual *vis = DefaultVisual(st->dpy, scr);
    int depth = DefaultDepth(st->dpy, scr);
    if (st->use_shm) {
        memset(&st->shm, 0, sizeof(st->shm));
        st->img = XShmCreateImage(st->dpy, vis, (unsigned)depth, ZPixmap, NULL, &st->shm,
                                  (unsigned)st->mon.width, (unsigned)st->mon.height);
        if (!st->img) return false;
        st->shm.shmid = shmget(IPC_PRIVATE, (size_t)st->img->bytes_per_line * st->img->height,
                               IPC_CREAT | 0600);
        if (st->shm.shmid < 0) { XDestroyImage(st->img); st->img = NULL; return false; }
        st->shm.shmaddr = st->img->data = shmat(st->shm.shmid, NULL, 0);
        /* Mark for removal now: the segment disappears when both sides detach,
         * even if this process crashes. */
        shmctl(st->shm.shmid, IPC_RMID, NULL);
        if (st->shm.shmaddr == (char *)-1) { st->img->data = NULL; XDestroyImage(st->img); st->img = NULL; return false; }
        st->shm.readOnly = False;
        if (!XShmAttach(st->dpy, &st->shm)) {
            shmdt(st->shm.shmaddr);
            st->img->data = NULL;
            XDestroyImage(st->img);
            st->img = NULL;
            return false;
        }
        XSync(st->dpy, False);
    }
    return true;
}

static bool grab(xstate_t *st) {
    if (st->use_shm) {
        return XShmGetImage(st->dpy, st->root, st->img, st->mon.x, st->mon.y, AllPlanes) != 0;
    }
    if (st->img) XDestroyImage(st->img);
    st->img = XGetImage(st->dpy, st->root, st->mon.x, st->mon.y, (unsigned)st->mon.width,
                        (unsigned)st->mon.height, AllPlanes, ZPixmap);
    return st->img != NULL;
}

static bool image_is_xrgb(const XImage *img) {
    return img && img->bits_per_pixel == 32 && img->byte_order == LSBFirst &&
           img->red_mask == 0xff0000 && img->green_mask == 0x00ff00 && img->blue_mask == 0x0000ff;
}

static void composite_cursor(xstate_t *st) {
    if (!st->have_fixes) return;
    XFixesCursorImage *ci = XFixesGetCursorImage(st->dpy);
    if (!ci) return;
    /* `pixels` is unsigned long[]; pack to 32-bit ARGB. */
    size_t n = (size_t)ci->width * ci->height;
    uint32_t stackbuf[64 * 64];
    uint32_t *argb = n <= 64 * 64 ? stackbuf : (uint32_t *)malloc(n * 4);
    if (argb) {
        for (size_t i = 0; i < n; i++) argb[i] = (uint32_t)ci->pixels[i];
        tr_x11_blend_cursor((uint8_t *)st->img->data, st->mon.width, st->mon.height,
                            st->img->bytes_per_line, argb, ci->width, ci->height,
                            ci->x - ci->xhot - st->mon.x, ci->y - ci->yhot - st->mon.y);
        if (argb != stackbuf) free(argb);
    }
    XFree(ci);
}

static void teardown(xstate_t *st) {
    if (!st->dpy) return;
    free_image(st);
    if (st->damage) XDamageDestroy(st->dpy, st->damage);
    tr_x11_close(st->dpy);
    memset(st, 0, sizeof(*st));
}

static bool setup(tr_capture_t *c, xstate_t *st) {
    memset(st, 0, sizeof(*st));
    st->dpy = (Display *)tr_x11_open();
    if (!st->dpy) return false;
    st->root = DefaultRootWindow(st->dpy);
    if (!tr_x11_find_monitor(st->dpy, c->display_id, &st->mon)) {
        teardown(st);
        return false;
    }
    st->use_shm = XShmQueryExtension(st->dpy) == True;
    if (st->use_shm && !alloc_image(st)) st->use_shm = false; /* e.g. remote X server */
    int err = 0, fev = 0, ferr = 0;
    if (XDamageQueryExtension(st->dpy, &st->damage_ev, &err)) {
        st->damage = XDamageCreate(st->dpy, st->root, XDamageReportNonEmpty);
    }
    st->have_fixes = XFixesQueryExtension(st->dpy, &fev, &ferr) == True;
    bool grabbed = grab(st);
    if (!grabbed && st->use_shm) {
        free_image(st);
        st->use_shm = false;
        grabbed = grab(st);
    }
    if (!grabbed || !image_is_xrgb(st->img)) {
        fprintf(stderr, "[capture/x11] unsupported visual or grab failed on %s\n", st->mon.name);
        teardown(st);
        return false;
    }
    fprintf(stderr, "[capture/x11] %s %dx%d+%d+%d shm=%d damage=%d\n", st->mon.name, st->mon.width,
            st->mon.height, st->mon.x, st->mon.y, st->use_shm, st->damage != 0);
    return true;
}

static bool wait_until(tr_capture_t *c, int64_t deadline_us) {
    struct pollfd wake = { .fd = c->wake_fd, .events = POLLIN };
    while (!atomic_load(&c->stop_req)) {
        int64_t remaining = deadline_us - now_us();
        if (remaining <= 0) return true;
        int rc = poll(&wake, 1, (int)((remaining + 999) / 1000));
        if (rc < 0 && errno != EINTR) return false;
        if (rc > 0) {
            uint64_t count;
            if (read(c->wake_fd, &count, sizeof(count)) < 0 && errno != EAGAIN) return false;
            if (atomic_load(&c->cursor_dirty) || atomic_load(&c->settle_req)) break;
        }
    }
    return !atomic_load(&c->stop_req);
}

void *tr_x11_capture_main(void *arg) {
    tr_capture_t *c = arg;
    int backoff_ms = 250;
    while (true) {
        xstate_t st;
        if (!setup(c, &st)) {
            if (!wait_until(c, now_us() + (int64_t)backoff_ms * 1000)) return NULL;
            if (backoff_ms < 4000) backoff_ms *= 2;
            continue;
        }
        backoff_ms = 250;

        int64_t next = now_us(), last_emit = 0, last_geom_check = now_us();
        bool dirty = true;
        int last_px = -1, last_py = -1;
        /* Any failure breaks out; the outer loop tears down and reopens. */
        for (;;) {
            if (!wait_until(c, next)) { teardown(&st); return NULL; }
            int fps = atomic_load(&c->target_fps);
            int64_t interval = 1000000 / (fps > 0 ? fps : 60);
            next += interval;
            int64_t now = now_us();
            if (next < now) next = now + interval; /* fell behind: do not burst */

            while (XPending(st.dpy)) {
                XEvent ev;
                XNextEvent(st.dpy, &ev);
                if (st.damage && ev.type == st.damage_ev + XDamageNotify) dirty = true;
            }
            if (st.damage && dirty) XDamageSubtract(st.dpy, st.damage, None, None);

            if (atomic_exchange(&c->cursor_dirty, false)) dirty = true;
            bool show_cursor = atomic_load(&c->show_cursor);
            if (show_cursor) {
                Window r, ch;
                int rx = 0, ry = 0, wx, wy;
                unsigned mask;
                if (XQueryPointer(st.dpy, st.root, &r, &ch, &rx, &ry, &wx, &wy, &mask) &&
                    (rx != last_px || ry != last_py)) {
                    dirty = true;
                    last_px = rx;
                    last_py = ry;
                }
            }
            /* Without DAMAGE poll at full rate; with it, a 2 fps safety
             * refresh covers compositors that bypass root damage. */
            if (!st.damage || now - last_emit > 500000) dirty = true;

            if (now - last_geom_check > 1000000) {
                last_geom_check = now;
                tr_x11_monitor_t m;
                if (!tr_x11_find_monitor(st.dpy, c->display_id, &m)) break;
                if (m.x != st.mon.x || m.y != st.mon.y || m.width != st.mon.width || m.height != st.mon.height) {
                    fprintf(stderr, "[capture/x11] %s changed to %dx%d, reopening\n", m.name, m.width, m.height);
                    break;
                }
            }

            bool settle = atomic_exchange(&c->settle_req, false);
            if (!dirty && !settle) continue;
            if (dirty && !grab(&st)) break;
            if (show_cursor && dirty) composite_cursor(&st);
            tr_frame_t f;
            memset(&f, 0, sizeof(f));
            f.width = (uint32_t)st.mon.width;
            f.height = (uint32_t)st.mon.height;
            f.stride = (uint32_t)st.img->bytes_per_line;
            f.drm_format = TR_DRM_FORMAT_XRGB8888;
            f.dmabuf_fd = -1;
            f.shm_data = (const uint8_t *)st.img->data;
            f.shm_size = (size_t)st.img->bytes_per_line * st.img->height;
            f.pts_us = now;
            f.is_settle = settle && !dirty;
            c->on_frame(&f, c->userdata);
            last_emit = now;
            dirty = false;
        }
        teardown(&st);
    }
}

int tr_x11_list_displays(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) return 0;
    void *dpy = tr_x11_open();
    if (!dpy) return 0;
    tr_x11_monitor_t mons[16];
    int n = tr_x11_monitors(dpy, mons, 16);
    tr_x11_close(dpy);
    if (n > max_out) n = max_out;
    for (int i = 0; i < n; i++) {
        tr_display_t *d = &out[i];
        memset(d, 0, sizeof(*d));
        snprintf(d->id, sizeof(d->id), "%s", mons[i].name);
        snprintf(d->name, sizeof(d->name), "%s", mons[i].name);
        d->x = mons[i].x;
        d->y = mons[i].y;
        d->width = mons[i].width;
        d->height = mons[i].height;
        d->refresh_hz = mons[i].refresh_hz;
        d->scale = 1.0f; /* X11 has no per-monitor scale */
        d->primary = mons[i].primary;
        d->headless = false;
    }
    return n;
}

void tr_x11_wake_dpms(void) {
    Display *dpy = (Display *)tr_x11_open();
    if (!dpy) return;
    int ev, er;
    if (DPMSQueryExtension(dpy, &ev, &er) && DPMSCapable(dpy)) DPMSForceLevel(dpy, DPMSModeOn);
    XResetScreenSaver(dpy);
    XForceScreenSaver(dpy, ScreenSaverReset);
    XSync(dpy, False);
    tr_x11_close(dpy);
}

#endif /* TAILREMOTE_HAS_X11 */
