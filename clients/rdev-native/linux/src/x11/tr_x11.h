#pragma once

/*
 * X11 desktop backend (Xorg sessions without Mutter: KDE Plasma X11, Xfce,
 * MATE, Cinnamon, LXQt, ...). Capture via MIT-SHM + DAMAGE, input via XTEST,
 * monitors via RandR 1.5, clipboard via ICCCM selections (with INCR).
 *
 * Every component opens its own Display connection; XInitThreads() is called
 * once before the first connection.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tr_capture.h"

/* A Wayland login often exports DISPLAY for Xwayland. Never capture that
 * compatibility window in place of the real Wayland desktop. */
bool tr_x11_active(void);
int tr_x11_list_displays(tr_display_t *out, int max_out);
void tr_x11_wake_dpms(void);
void *tr_x11_capture_main(void *arg);

typedef struct {
    char name[64];  /* RandR monitor name (e.g. "DP-1"), or "X11-0" for the whole screen */
    int  x, y, width, height;
    int  refresh_hz;
    bool primary;
} tr_x11_monitor_t;

/* Opaque Xlib Display* (void to keep Xlib out of the public headers). */
void *tr_x11_open(void);
void  tr_x11_close(void *dpy);

/* List monitors; returns count (0 on failure). Falls back to the whole root window. */
int  tr_x11_monitors(void *dpy, tr_x11_monitor_t *out, int max_out);
/* Find a monitor by id ("" / NULL = primary, else first). */
bool tr_x11_find_monitor(void *dpy, const char *id, tr_x11_monitor_t *out);

/* Pure helpers (unit-tested). */
/* Composite a premultiplied ARGB32 cursor onto an XRGB8888 frame. */
void tr_x11_blend_cursor(uint8_t *frame, int fw, int fh, int stride,
                         const uint32_t *argb, int cw, int ch, int cx, int cy);
/* Accumulate wheel pixel deltas into discrete clicks (50 px per click). */
int  tr_x11_wheel_clicks(double *accum, double delta);
/* DOM button index (0 left,1 middle,2 right,3 back,4 forward) -> X button, 0 if invalid. */
unsigned tr_x11_button(uint32_t index);
