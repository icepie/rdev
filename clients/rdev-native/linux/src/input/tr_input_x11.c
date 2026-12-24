#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * X11 input via XTEST. Pointer coordinates are mapped onto the selected RandR
 * monitor; keys use evdev keycode + 8 (the xkb "evdev" rules every modern
 * Xorg uses). Text input types keysyms, temporarily binding a spare keycode
 * for keysyms that are not on the current layout (the xdotool technique).
 */

#include "tr_input_wayland_internal.h"

#ifdef TAILREMOTE_HAS_X11

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include "x11/tr_x11.h"

struct tr_x11_input {
    pthread_mutex_t mu;
    Display *dpy;
    char display_id[64];
    tr_x11_monitor_t mon;
    bool mon_valid;
    uint64_t pressed[4];
    uint64_t synth[4];
    uint32_t held_buttons;
    double wheel_x, wheel_y;
};

static bool is_mod(uint32_t k) {
    return k == TR_KEY_LEFTCTRL || k == TR_KEY_RIGHTCTRL || k == TR_KEY_LEFTSHIFT || k == TR_KEY_RIGHTSHIFT ||
           k == TR_KEY_LEFTALT || k == TR_KEY_RIGHTALT || k == TR_KEY_LEFTMETA || k == TR_KEY_RIGHTMETA;
}

static bool ensure_dpy(tr_x11_input_t *x) {
    if (x->dpy) return true;
    x->dpy = (Display *)tr_x11_open();
    if (!x->dpy) return false;
    int ev, er, maj, min;
    if (!XTestQueryExtension(x->dpy, &ev, &er, &maj, &min)) {
        fprintf(stderr, "[input/x11] XTEST extension missing\n");
        tr_x11_close(x->dpy);
        x->dpy = NULL;
        return false;
    }
    x->mon_valid = tr_x11_find_monitor(x->dpy, x->display_id, &x->mon);
    return true;
}

static void send_key(tr_x11_input_t *x, uint32_t evdev, bool down) {
    XTestFakeKeyEvent(x->dpy, evdev + 8, down ? True : False, CurrentTime);
    tr_input_key_bitset_set(x->pressed, evdev, down);
}

tr_x11_input_t *tr_x11_input_create(const char *display_id) {
    tr_x11_input_t *x = (tr_x11_input_t *)calloc(1, sizeof(*x));
    if (!x) return NULL;
    if (pthread_mutex_init(&x->mu, NULL) != 0) {
        free(x);
        return NULL;
    }
    if (display_id) snprintf(x->display_id, sizeof(x->display_id), "%s", display_id);
    if (!ensure_dpy(x)) {
        pthread_mutex_destroy(&x->mu);
        free(x);
        return NULL;
    }
    return x;
}

void tr_x11_input_set_output(tr_x11_input_t *x, const char *display_id) {
    pthread_mutex_lock(&x->mu);
    snprintf(x->display_id, sizeof(x->display_id), "%s", display_id ? display_id : "");
    x->mon_valid = x->dpy && tr_x11_find_monitor(x->dpy, x->display_id, &x->mon);
    pthread_mutex_unlock(&x->mu);
}

void tr_x11_input_move(tr_x11_input_t *x, double nx, double ny) {
    if (!isfinite(nx)) nx = 0;
    if (!isfinite(ny)) ny = 0;
    nx = nx < 0 ? 0 : nx > 1 ? 1 : nx;
    ny = ny < 0 ? 0 : ny > 1 ? 1 : ny;
    pthread_mutex_lock(&x->mu);
    if (ensure_dpy(x)) {
        if (!x->mon_valid) x->mon_valid = tr_x11_find_monitor(x->dpy, x->display_id, &x->mon);
        if (x->mon_valid) {
            int px = x->mon.x + (int)lround(nx * (x->mon.width - 1));
            int py = x->mon.y + (int)lround(ny * (x->mon.height - 1));
            XTestFakeMotionEvent(x->dpy, -1, px, py, CurrentTime);
            XFlush(x->dpy);
        }
    }
    pthread_mutex_unlock(&x->mu);
}

void tr_x11_input_button(tr_x11_input_t *x, uint32_t idx, bool down) {
    unsigned b = tr_x11_button(idx);
    if (!b) return;
    pthread_mutex_lock(&x->mu);
    if (ensure_dpy(x)) {
        XTestFakeButtonEvent(x->dpy, b, down ? True : False, CurrentTime);
        XFlush(x->dpy);
        if (down) x->held_buttons |= 1u << idx;
        else x->held_buttons &= ~(1u << idx);
    }
    pthread_mutex_unlock(&x->mu);
}

static void click(Display *d, unsigned b, int n) {
    for (int i = 0; i < n && i < 50; i++) {
        XTestFakeButtonEvent(d, b, True, CurrentTime);
        XTestFakeButtonEvent(d, b, False, CurrentTime);
    }
}

void tr_x11_input_wheel(tr_x11_input_t *x, double dx, double dy) {
    pthread_mutex_lock(&x->mu);
    if (ensure_dpy(x)) {
        int cy = tr_x11_wheel_clicks(&x->wheel_y, dy);
        int cx = tr_x11_wheel_clicks(&x->wheel_x, dx);
        /* X core buttons: 4 up, 5 down, 6 left, 7 right. */
        if (cy > 0) click(x->dpy, 5, cy);
        if (cy < 0) click(x->dpy, 4, -cy);
        if (cx > 0) click(x->dpy, 7, cx);
        if (cx < 0) click(x->dpy, 6, -cx);
        if (cx || cy) XFlush(x->dpy);
    }
    pthread_mutex_unlock(&x->mu);
}

void tr_x11_input_key(tr_x11_input_t *x, uint32_t k, bool down, uint8_t mods) {
    if (k == 0 || k >= 248) return; /* X keycodes stop at 255 */
    pthread_mutex_lock(&x->mu);
    if (!ensure_dpy(x)) {
        pthread_mutex_unlock(&x->mu);
        return;
    }
    if (!is_mod(k) && down) {
        static const struct { uint8_t bit; uint32_t l, r; } mm[] = {
            { TR_MOD_SHIFT, TR_KEY_LEFTSHIFT, TR_KEY_RIGHTSHIFT },
            { TR_MOD_CTRL,  TR_KEY_LEFTCTRL,  TR_KEY_RIGHTCTRL },
            { TR_MOD_ALT,   TR_KEY_LEFTALT,   TR_KEY_RIGHTALT },
            { TR_MOD_META,  TR_KEY_LEFTMETA,  TR_KEY_RIGHTMETA },
        };
        for (size_t i = 0; i < sizeof(mm) / sizeof(mm[0]); i++) {
            bool want = (mods & mm[i].bit) != 0;
            bool have = tr_input_key_bitset_get(x->pressed, mm[i].l) || tr_input_key_bitset_get(x->pressed, mm[i].r);
            if (want && !have) {
                send_key(x, mm[i].l, true);
                tr_input_key_bitset_set(x->synth, mm[i].l, true);
            } else if (!want && have && tr_input_key_bitset_get(x->synth, mm[i].l)) {
                send_key(x, mm[i].l, false);
                tr_input_key_bitset_set(x->synth, mm[i].l, false);
            }
        }
    }
    if (is_mod(k)) tr_input_key_bitset_set(x->synth, k, false);
    send_key(x, k, down);
    if (!is_mod(k) && !down) {
        for (uint32_t m = 0; m < 256; m++) {
            if (tr_input_key_bitset_get(x->synth, m)) {
                send_key(x, m, false);
                tr_input_key_bitset_set(x->synth, m, false);
            }
        }
    }
    XFlush(x->dpy);
    pthread_mutex_unlock(&x->mu);
}

/* Type one keysym: use an existing keycode (with Shift for level 1) or
 * temporarily bind it to a keycode that has no symbols. */
static void type_keysym(tr_x11_input_t *x, KeySym sym) {
    Display *d = x->dpy;
    KeyCode kc = XKeysymToKeycode(d, sym);
    if (kc) {
        bool shift = XkbKeycodeToKeysym(d, kc, 0, 0) != sym && XkbKeycodeToKeysym(d, kc, 0, 1) == sym;
        if (XkbKeycodeToKeysym(d, kc, 0, 0) == sym || shift) {
            KeyCode sh = XKeysymToKeycode(d, XK_Shift_L);
            if (shift && sh) XTestFakeKeyEvent(d, sh, True, CurrentTime);
            XTestFakeKeyEvent(d, kc, True, CurrentTime);
            XTestFakeKeyEvent(d, kc, False, CurrentTime);
            if (shift && sh) XTestFakeKeyEvent(d, sh, False, CurrentTime);
            return;
        }
    }
    int minkc = 0, maxkc = 0, per = 0;
    XDisplayKeycodes(d, &minkc, &maxkc);
    KeySym *map = XGetKeyboardMapping(d, (KeyCode)minkc, maxkc - minkc + 1, &per);
    if (!map) return;
    int spare = 0;
    for (int c = maxkc; c >= minkc && !spare; c--) {
        bool empty = true;
        for (int j = 0; j < per; j++) {
            if (map[(c - minkc) * per + j] != NoSymbol) { empty = false; break; }
        }
        if (empty) spare = c;
    }
    XFree(map);
    if (!spare) return;
    KeySym syms[2] = { sym, sym };
    XChangeKeyboardMapping(d, spare, 2, syms, 1);
    XSync(d, False);
    XTestFakeKeyEvent(d, (unsigned)spare, True, CurrentTime);
    XTestFakeKeyEvent(d, (unsigned)spare, False, CurrentTime);
    XSync(d, False);
    KeySym none[2] = { NoSymbol, NoSymbol };
    XChangeKeyboardMapping(d, spare, 2, none, 1);
    XSync(d, False);
}

void tr_x11_input_text(tr_x11_input_t *x, const char *utf8) {
    if (!utf8) return;
    const char *p = utf8;
    pthread_mutex_lock(&x->mu);
    if (ensure_dpy(x)) {
        uint32_t cp;
        while (p - utf8 < 4096 && tr_xkb_utf8_next(&p, &cp)) {
            KeySym sym;
            switch (cp) {
            case '\r': case '\n': sym = XK_Return; break;
            case '\t': sym = XK_Tab; break;
            case '\b': sym = XK_BackSpace; break;
            case 0x1b: sym = XK_Escape; break;
            case 0x7f: sym = XK_Delete; break;
            default:
                if (cp < 0x20) continue;
                sym = cp <= 0xff ? cp : 0x01000000u | cp;
            }
            type_keysym(x, sym);
        }
        XFlush(x->dpy);
    }
    pthread_mutex_unlock(&x->mu);
}

void tr_x11_input_release_all(tr_x11_input_t *x) {
    pthread_mutex_lock(&x->mu);
    if (x->dpy) {
        for (uint32_t i = 0; i < 5; i++) {
            if (x->held_buttons & (1u << i)) XTestFakeButtonEvent(x->dpy, tr_x11_button(i), False, CurrentTime);
        }
        for (uint32_t k = 0; k < 248; k++) {
            if (tr_input_key_bitset_get(x->pressed, k)) XTestFakeKeyEvent(x->dpy, k + 8, False, CurrentTime);
        }
        XFlush(x->dpy);
    }
    x->held_buttons = 0;
    memset(x->pressed, 0, sizeof(x->pressed));
    memset(x->synth, 0, sizeof(x->synth));
    pthread_mutex_unlock(&x->mu);
}

void tr_x11_input_destroy(tr_x11_input_t *x) {
    if (!x) return;
    tr_x11_input_release_all(x);
    tr_x11_close(x->dpy);
    pthread_mutex_destroy(&x->mu);
    free(x);
}

#endif /* TAILREMOTE_HAS_X11 */
