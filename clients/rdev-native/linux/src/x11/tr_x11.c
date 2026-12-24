#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "x11/tr_x11.h"

#ifdef TAILREMOTE_HAS_X11 /* only the X11 backend calls these */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>

static pthread_once_t g_threads_once = PTHREAD_ONCE_INIT;
static void init_threads(void) { XInitThreads(); }

bool tr_x11_active(void) {
    const char *display = getenv("DISPLAY");
    if (!display || !display[0]) return false;
    const char *type = getenv("XDG_SESSION_TYPE");
    const char *wayland = getenv("WAYLAND_DISPLAY");
    return !(wayland && wayland[0]) && !getenv("WAYLAND_SOCKET") &&
           !(type && strcmp(type, "wayland") == 0);
}

static int quiet_errors(Display *d, XErrorEvent *e) {
    (void)d;
    (void)e;
    return 0; /* BadWindow from vanished requestors etc. must not exit() */
}

void *tr_x11_open(void) {
    pthread_once(&g_threads_once, init_threads);
    Display *d = XOpenDisplay(NULL);
    if (d) XSetErrorHandler(quiet_errors);
    return d;
}

void tr_x11_close(void *dpy) {
    if (dpy) XCloseDisplay((Display *)dpy);
}

static int mode_refresh(XRRScreenResources *res, RRMode id) {
    for (int i = 0; res && i < res->nmode; i++) {
        XRRModeInfo *m = &res->modes[i];
        if (m->id != id) continue;
        double vt = (double)m->vTotal;
        if (m->modeFlags & RR_DoubleScan) vt *= 2;
        if (m->modeFlags & RR_Interlace) vt /= 2;
        if (m->hTotal && vt > 0) return (int)((double)m->dotClock / ((double)m->hTotal * vt) + 0.5);
    }
    return 0;
}

int tr_x11_monitors(void *dpyv, tr_x11_monitor_t *out, int max_out) {
    Display *dpy = (Display *)dpyv;
    if (!dpy || !out || max_out <= 0) return 0;
    Window root = DefaultRootWindow(dpy);
    XWindowAttributes attrs;
    if (!XGetWindowAttributes(dpy, root, &attrs)) return 0;
    const int width = attrs.width;
    const int height = attrs.height;
    int n = 0, ev, er;
    int major = 0, minor = 0;
    if (XRRQueryExtension(dpy, &ev, &er) && XRRQueryVersion(dpy, &major, &minor) &&
        (major > 1 || (major == 1 && minor >= 5))) {
        int nmon = 0;
        XRRMonitorInfo *mons = XRRGetMonitors(dpy, root, True, &nmon);
        XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, root);
        for (int i = 0; mons && i < nmon && n < max_out; i++) {
            /* Some virtual servers keep stale RandR geometry after a resize.
             * Capture and input must fit the same root window. */
            if (mons[i].x < 0 || mons[i].y < 0 || mons[i].width <= 0 || mons[i].height <= 0 ||
                mons[i].width > width - mons[i].x || mons[i].height > height - mons[i].y) {
                continue;
            }
            tr_x11_monitor_t *m = &out[n];
            memset(m, 0, sizeof(*m));
            char *name = mons[i].name ? XGetAtomName(dpy, mons[i].name) : NULL;
            snprintf(m->name, sizeof(m->name), "%s", name && name[0] ? name : "X11-0");
            if (name) XFree(name);
            m->x = mons[i].x;
            m->y = mons[i].y;
            m->width = mons[i].width;
            m->height = mons[i].height;
            m->primary = mons[i].primary != 0;
            m->refresh_hz = 60;
            if (res && mons[i].noutput > 0) {
                XRROutputInfo *oi = XRRGetOutputInfo(dpy, res, mons[i].outputs[0]);
                if (oi && oi->crtc) {
                    XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy, res, oi->crtc);
                    if (ci) {
                        int hz = mode_refresh(res, ci->mode);
                        if (hz > 0) m->refresh_hz = hz;
                        XRRFreeCrtcInfo(ci);
                    }
                }
                if (oi) XRRFreeOutputInfo(oi);
            }
            n++;
        }
        if (res) XRRFreeScreenResources(res);
        if (mons) XRRFreeMonitors(mons);
    }
    if (n == 0) {
        memset(&out[0], 0, sizeof(out[0]));
        snprintf(out[0].name, sizeof(out[0].name), "X11-0");
        out[0].width = width;
        out[0].height = height;
        out[0].refresh_hz = 60;
        out[0].primary = true;
        n = 1;
    }
    bool any_primary = false;
    for (int i = 0; i < n; i++) any_primary |= out[i].primary;
    if (!any_primary) out[0].primary = true;
    return n;
}

bool tr_x11_find_monitor(void *dpy, const char *id, tr_x11_monitor_t *out) {
    tr_x11_monitor_t mons[16];
    int n = tr_x11_monitors(dpy, mons, 16);
    if (n <= 0) return false;
    if (id && id[0]) {
        for (int i = 0; i < n; i++) {
            if (strcmp(mons[i].name, id) == 0) { *out = mons[i]; return true; }
        }
        return false;
    }
    for (int i = 0; i < n; i++) {
        if (mons[i].primary) { *out = mons[i]; return true; }
    }
    *out = mons[0];
    return true;
}

#endif /* TAILREMOTE_HAS_X11 */
