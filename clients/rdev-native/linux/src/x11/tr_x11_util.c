/* Pure helpers of the X11 backend (no Xlib). */
#include "x11/tr_x11.h"

#include <math.h>

void tr_x11_blend_cursor(uint8_t *frame, int fw, int fh, int stride,
                         const uint32_t *argb, int cw, int ch, int cx, int cy) {
    if (!frame || !argb || fw <= 0 || fh <= 0 || cw <= 0 || ch <= 0 || stride < fw * 4) return;
    for (int y = 0; y < ch; y++) {
        int fy = cy + y;
        if (fy < 0 || fy >= fh) continue;
        uint8_t *row = frame + (size_t)fy * (size_t)stride;
        for (int x = 0; x < cw; x++) {
            int fx = cx + x;
            if (fx < 0 || fx >= fw) continue;
            uint32_t p = argb[(size_t)y * (size_t)cw + (size_t)x];
            uint32_t a = p >> 24;
            if (a == 0) continue;
            uint8_t *d = row + (size_t)fx * 4; /* B G R X */
            uint32_t ia = 255u - a;
            /* XFixes cursor images are premultiplied: dst = src + dst*(1-a). */
            uint32_t b = (p & 0xff) + (d[0] * ia + 127) / 255;
            uint32_t g = ((p >> 8) & 0xff) + (d[1] * ia + 127) / 255;
            uint32_t r = ((p >> 16) & 0xff) + (d[2] * ia + 127) / 255;
            d[0] = (uint8_t)(b > 255 ? 255 : b);
            d[1] = (uint8_t)(g > 255 ? 255 : g);
            d[2] = (uint8_t)(r > 255 ? 255 : r);
        }
    }
}

int tr_x11_wheel_clicks(double *accum, double delta) {
    if (!accum) return 0;
    if (!isfinite(delta)) return 0;
    if (delta > 10000) delta = 10000;
    if (delta < -10000) delta = -10000;
    /* A new gesture in the opposite direction drops the leftover. */
    if ((*accum > 0 && delta < 0) || (*accum < 0 && delta > 0)) *accum = 0;
    *accum += delta;
    int clicks = (int)(*accum / 50.0);
    *accum -= clicks * 50.0;
    return clicks;
}

unsigned tr_x11_button(uint32_t index) {
    switch (index) {
    case 0: return 1; /* left */
    case 1: return 2; /* middle */
    case 2: return 3; /* right */
    case 3: return 8; /* back */
    case 4: return 9; /* forward */
    default: return 0;
    }
}
