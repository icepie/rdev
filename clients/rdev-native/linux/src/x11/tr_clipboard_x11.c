#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * X11 CLIPBOARD selection (ICCCM). Writes are served by a background owner
 * thread with its own connection and window (TARGETS, text aliases, INCR for
 * large data). Reads convert TARGETS, pick a type, and convert it (INCR
 * aware) on a short-lived connection.
 */

#include "x11/tr_clipboard_x11.h"

#ifdef TAILREMOTE_HAS_X11

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>

#include "tr_input.h"
#include "x11/tr_x11.h"

#define CLIP_MAX (16u * 1024u * 1024u)
#define MAX_XFERS 8

typedef struct {
    Window req;
    Atom prop, type;
    size_t off;
    bool active;
} xfer_t;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t thread;
    bool running;
    int wake[2];
    Display *dpy;
    Window win;
    Atom CLIPBOARD, TARGETS, TIMESTAMP, INCR, UTF8, TEXT, MULTIPLE;
    /* owned data */
    uint8_t *data;
    size_t len;
    char mime[128];
    bool own;          /* we are the selection owner */
    bool want_own;     /* pending request for the thread */
    unsigned gen, done_gen;
    xfer_t xfers[MAX_XFERS];
    size_t chunk;
} g = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .wake = { -1, -1 } };

static bool is_text_mime(const char *m) {
    return strncmp(m, "text/", 5) == 0 || strcmp(m, "UTF8_STRING") == 0 ||
           strcmp(m, "STRING") == 0 || strcmp(m, "TEXT") == 0;
}

/* Is `target` a type we can serve for the current data? */
static bool serves(Atom target) {
    if (!g.data) return false;
    char *name = XGetAtomName(g.dpy, target);
    if (!name) return false;
    bool ok = strcmp(name, g.mime) == 0;
    if (!ok && is_text_mime(g.mime)) {
        ok = target == g.UTF8 || target == XA_STRING || target == g.TEXT ||
             strcmp(name, "text/plain") == 0 || strcmp(name, "text/plain;charset=utf-8") == 0;
    }
    XFree(name);
    return ok;
}

static void notify(XSelectionRequestEvent *r, Atom prop) {
    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xselection.type = SelectionNotify;
    ev.xselection.display = r->display;
    ev.xselection.requestor = r->requestor;
    ev.xselection.selection = r->selection;
    ev.xselection.target = r->target;
    ev.xselection.property = prop;
    ev.xselection.time = r->time;
    XSendEvent(g.dpy, r->requestor, False, 0, &ev);
}

static void handle_request(XSelectionRequestEvent *r) {
    Atom prop = r->property != None ? r->property : r->target; /* obsolete clients */
    if (r->target == g.TARGETS) {
        Atom t[8];
        int n = 0;
        t[n++] = g.TARGETS;
        t[n++] = g.TIMESTAMP;
        t[n++] = XInternAtom(g.dpy, g.mime, False);
        if (is_text_mime(g.mime)) {
            t[n++] = g.UTF8;
            t[n++] = XA_STRING;
            t[n++] = g.TEXT;
            t[n++] = XInternAtom(g.dpy, "text/plain", False);
        }
        XChangeProperty(g.dpy, r->requestor, prop, XA_ATOM, 32, PropModeReplace, (unsigned char *)t, n);
        notify(r, prop);
        return;
    }
    if (r->target == g.TIMESTAMP) {
        long ts = CurrentTime;
        XChangeProperty(g.dpy, r->requestor, prop, XA_INTEGER, 32, PropModeReplace, (unsigned char *)&ts, 1);
        notify(r, prop);
        return;
    }
    if (!g.own || !serves(r->target)) {
        notify(r, None); /* refuse */
        return;
    }
    if (g.len <= g.chunk) {
        XChangeProperty(g.dpy, r->requestor, prop, r->target, 8, PropModeReplace, g.data, (int)g.len);
        notify(r, prop);
        return;
    }
    /* INCR: announce size, then send chunks as the requestor deletes the property. */
    int slot = -1;
    for (int i = 0; i < MAX_XFERS; i++) if (!g.xfers[i].active) { slot = i; break; }
    if (slot < 0) { notify(r, None); return; }
    g.xfers[slot] = (xfer_t){ r->requestor, prop, r->target, 0, true };
    XSelectInput(g.dpy, r->requestor, PropertyChangeMask);
    long size = (long)g.len;
    XChangeProperty(g.dpy, r->requestor, prop, g.INCR, 32, PropModeReplace, (unsigned char *)&size, 1);
    notify(r, prop);
}

static void handle_property(XPropertyEvent *p) {
    if (p->state != PropertyDelete) return;
    for (int i = 0; i < MAX_XFERS; i++) {
        xfer_t *x = &g.xfers[i];
        if (!x->active || x->req != p->window || x->prop != p->atom) continue;
        size_t left = g.data && x->off < g.len ? g.len - x->off : 0;
        size_t n = left < g.chunk ? left : g.chunk;
        XChangeProperty(g.dpy, x->req, x->prop, x->type, 8, PropModeReplace,
                        g.data ? g.data + x->off : (unsigned char *)"", (int)n);
        x->off += n;
        if (n == 0) { /* zero-length chunk ends the transfer */
            x->active = false;
            XSelectInput(g.dpy, x->req, NoEventMask);
        }
    }
}

static void *owner_main(void *arg) {
    (void)arg;
    int xfd = ConnectionNumber(g.dpy);
    for (;;) {
        pthread_mutex_lock(&g.mu);
        bool run = g.running;
        if (g.want_own) {
            g.want_own = false;
            XSetSelectionOwner(g.dpy, g.CLIPBOARD, g.win, CurrentTime);
            g.own = XGetSelectionOwner(g.dpy, g.CLIPBOARD) == g.win;
            g.done_gen = g.gen;
            pthread_cond_broadcast(&g.cv);
        }
        while (XPending(g.dpy)) {
            XEvent ev;
            XNextEvent(g.dpy, &ev);
            if (ev.type == SelectionRequest) handle_request(&ev.xselectionrequest);
            else if (ev.type == SelectionClear && ev.xselectionclear.window == g.win) g.own = false;
            else if (ev.type == PropertyNotify) handle_property(&ev.xproperty);
        }
        XFlush(g.dpy);
        pthread_mutex_unlock(&g.mu);
        if (!run) break;
        struct pollfd pf[2] = { { xfd, POLLIN, 0 }, { g.wake[0], POLLIN, 0 } };
        if (poll(pf, 2, 1000) > 0 && (pf[1].revents & POLLIN)) {
            char b[64];
            while (read(g.wake[0], b, sizeof(b)) > 0) {}
        }
    }
    return NULL;
}

static bool start_owner_locked(void) {
    if (g.running) return true;
    g.dpy = (Display *)tr_x11_open();
    if (!g.dpy) return false;
    if (pipe2(g.wake, O_NONBLOCK | O_CLOEXEC) != 0) { tr_x11_close(g.dpy); g.dpy = NULL; return false; }
    g.win = XCreateSimpleWindow(g.dpy, DefaultRootWindow(g.dpy), -10, -10, 1, 1, 0, 0, 0);
    g.CLIPBOARD = XInternAtom(g.dpy, "CLIPBOARD", False);
    g.TARGETS = XInternAtom(g.dpy, "TARGETS", False);
    g.TIMESTAMP = XInternAtom(g.dpy, "TIMESTAMP", False);
    g.INCR = XInternAtom(g.dpy, "INCR", False);
    g.UTF8 = XInternAtom(g.dpy, "UTF8_STRING", False);
    g.TEXT = XInternAtom(g.dpy, "TEXT", False);
    g.MULTIPLE = XInternAtom(g.dpy, "MULTIPLE", False);
    long maxreq = XExtendedMaxRequestSize(g.dpy);
    if (maxreq <= 0) maxreq = XMaxRequestSize(g.dpy);
    g.chunk = (size_t)maxreq * 4 / 2;
    if (g.chunk > 256 * 1024) g.chunk = 256 * 1024;
    if (g.chunk < 4096) g.chunk = 4096;
    g.running = true;
    if (pthread_create(&g.thread, NULL, owner_main, NULL) != 0) {
        g.running = false;
        XDestroyWindow(g.dpy, g.win);
        tr_x11_close(g.dpy);
        g.dpy = NULL;
        return false;
    }
    return true;
}

int tr_clipboard_x11_write(const char *mime, const uint8_t *data, size_t len) {
    if (!data || len > CLIP_MAX) return -1;
    if (!mime || !mime[0]) mime = "text/plain;charset=utf-8";
    uint8_t *copy = (uint8_t *)malloc(len ? len : 1);
    if (!copy) return -1;
    memcpy(copy, data, len);
    pthread_mutex_lock(&g.mu);
    if (!start_owner_locked()) {
        pthread_mutex_unlock(&g.mu);
        free(copy);
        return -1;
    }
    for (int i = 0; i < MAX_XFERS; i++) g.xfers[i].active = false; /* old data gone */
    free(g.data);
    g.data = copy;
    g.len = len;
    snprintf(g.mime, sizeof(g.mime), "%s", mime);
    g.want_own = true;
    unsigned my = ++g.gen;
    (void)!write(g.wake[1], "w", 1);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 2;
    while (g.done_gen < my) {
        if (pthread_cond_timedwait(&g.cv, &g.mu, &ts) == ETIMEDOUT) break;
    }
    int rc = g.done_gen >= my && g.own ? 0 : -1;
    pthread_mutex_unlock(&g.mu);
    return rc;
}

/* ---- reading ---- */

static bool wait_event(Display *d, Window w, int type, XEvent *out, int timeout_ms) {
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        while (XPending(d)) {
            XNextEvent(d, out);
            if (out->type == type && out->xany.window == w) return true;
        }
        struct timespec t1;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long el = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        if (el >= timeout_ms) return false;
        struct pollfd pf = { ConnectionNumber(d), POLLIN, 0 };
        poll(&pf, 1, (int)(timeout_ms - el));
    }
}

/* Convert CLIPBOARD to `target` into *out. Returns 0 on success. */
static int convert(Display *d, Window w, Atom sel, Atom target, uint8_t **out, size_t *out_len, Atom *type_out) {
    Atom prop = XInternAtom(d, "TR_CLIP", False);
    Atom INCR = XInternAtom(d, "INCR", False);
    XDeleteProperty(d, w, prop);
    XConvertSelection(d, sel, target, prop, w, CurrentTime);
    XFlush(d);
    XEvent ev;
    if (!wait_event(d, w, SelectionNotify, &ev, 3000)) return -1;
    if (ev.xselection.property == None) return -1;

    Atom type = None;
    int fmt = 0;
    unsigned long n = 0, after = 0;
    unsigned char *p = NULL;
    if (XGetWindowProperty(d, w, prop, 0, (long)(CLIP_MAX / 4), True, AnyPropertyType, &type, &fmt, &n,
                           &after, &p) != Success) return -1;
    if (after != 0 || type == None || (fmt != 8 && type != XA_ATOM && type != INCR)) {
        if (p) XFree(p);
        return -1;
    }
    if (type_out) *type_out = type;
    if (type == INCR) {
        if (p) XFree(p);
        size_t cap = 65536, used = 0;
        uint8_t *buf = (uint8_t *)malloc(cap);
        if (!buf) return -1;
        for (;;) {
            if (!wait_event(d, w, PropertyNotify, &ev, 3000)) { free(buf); return -1; }
            if (ev.xproperty.atom != prop || ev.xproperty.state != PropertyNewValue) continue;
            if (XGetWindowProperty(d, w, prop, 0, (long)(CLIP_MAX / 4), True, AnyPropertyType, &type, &fmt,
                                   &n, &after, &p) != Success) { free(buf); return -1; }
            if (after || fmt != 8 || type == None) {
                if (p) XFree(p);
                free(buf);
                return -1;
            }
            size_t bytes = (size_t)n;
            if (bytes == 0) { if (p) XFree(p); break; }
            if (used + bytes > CLIP_MAX) { if (p) XFree(p); free(buf); return -1; }
            if (used + bytes >= cap) {
                while (used + bytes >= cap) cap *= 2;
                uint8_t *nb = (uint8_t *)realloc(buf, cap);
                if (!nb) { if (p) XFree(p); free(buf); return -1; }
                buf = nb;
            }
            memcpy(buf + used, p, bytes);
            used += bytes;
            XFree(p);
        }
        buf[used] = 0;
        *out = buf;
        *out_len = used;
        return 0;
    }
    size_t bytes = (size_t)n * (size_t)(fmt == 32 ? sizeof(long) : (size_t)fmt / 8);
    uint8_t *buf = (uint8_t *)malloc(bytes + 1);
    if (!buf) { if (p) XFree(p); return -1; }
    if (bytes) memcpy(buf, p, bytes);
    buf[bytes] = 0;
    if (p) XFree(p);
    *out = buf;
    *out_len = bytes;
    return 0;
}

int tr_clipboard_x11_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out) {
    if (!data_out || !len_out) return -1;
    *data_out = NULL;
    *len_out = 0;
    pthread_mutex_lock(&g.mu);
    if (g.running && g.own && g.data && g.dpy &&
        XGetSelectionOwner(g.dpy, g.CLIPBOARD) == g.win) {
        uint8_t *c = (uint8_t *)malloc(g.len + 1);
        if (c) {
            memcpy(c, g.data, g.len);
            c[g.len] = 0;
        }
        size_t l = g.len;
        if (mime_out && mime_cap) snprintf(mime_out, mime_cap, "%s", is_text_mime(g.mime) ? "text/plain;charset=utf-8" : g.mime);
        pthread_mutex_unlock(&g.mu);
        if (!c) return -1;
        *data_out = c;
        *len_out = l;
        return 0;
    }
    pthread_mutex_unlock(&g.mu);

    Display *d = (Display *)tr_x11_open();
    if (!d) return -1;
    Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), -10, -10, 1, 1, 0, 0, 0);
    XSelectInput(d, w, PropertyChangeMask);
    Atom sel = XInternAtom(d, "CLIPBOARD", False);
    int rc = -1;
    if (XGetSelectionOwner(d, sel) != None) {
        char offered[2048] = "";
        uint8_t *tl = NULL;
        size_t tlen = 0;
        Atom ttype = None;
        if (convert(d, w, sel, XInternAtom(d, "TARGETS", False), &tl, &tlen, &ttype) == 0 && ttype == XA_ATOM) {
            const long *atoms = (const long *)tl;
            size_t na = tlen / sizeof(long);
            for (size_t i = 0; i < na; i++) {
                char *nm = XGetAtomName(d, (Atom)atoms[i]);
                if (!nm) continue;
                size_t ol = strlen(offered);
                snprintf(offered + ol, sizeof(offered) - ol, "%s%s", ol ? "\n" : "", nm);
                XFree(nm);
            }
        }
        free(tl);
        const char *pick = offered[0] ? tr_clipboard_pick_mime(offered, mime_out, mime_cap, true)
                                      : "UTF8_STRING";
        if (pick) {
            char chosen[128];
            snprintf(chosen, sizeof(chosen), "%s", pick);
            Atom type = None;
            rc = convert(d, w, sel, XInternAtom(d, chosen, False), data_out, len_out, &type);
            if (rc == 0 && mime_out && mime_cap) {
                snprintf(mime_out, mime_cap, "%s",
                         is_text_mime(chosen) && strcmp(chosen, "text/uri-list") != 0
                             ? "text/plain;charset=utf-8" : chosen);
            }
        }
    }
    XDestroyWindow(d, w);
    tr_x11_close(d);
    return rc;
}

void tr_clipboard_x11_shutdown(void) {
    pthread_mutex_lock(&g.mu);
    bool was = g.running;
    g.running = false;
    if (was) (void)!write(g.wake[1], "q", 1);
    pthread_mutex_unlock(&g.mu);
    if (!was) return;
    pthread_join(g.thread, NULL);
    pthread_mutex_lock(&g.mu);
    XDestroyWindow(g.dpy, g.win);
    tr_x11_close(g.dpy);
    g.dpy = NULL;
    close(g.wake[0]);
    close(g.wake[1]);
    g.wake[0] = g.wake[1] = -1;
    free(g.data);
    g.data = NULL;
    g.own = false;
    pthread_mutex_unlock(&g.mu);
}

#endif
