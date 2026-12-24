#include "x11/tr_x11.h"

#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

int main(void) {
    unsetenv("WAYLAND_SOCKET");
    unsetenv("WAYLAND_DISPLAY");
    unsetenv("XDG_SESSION_TYPE");
    unsetenv("DISPLAY");
    CHECK(!tr_x11_active());
    setenv("DISPLAY", ":0", 1);
    CHECK(tr_x11_active());
    setenv("WAYLAND_DISPLAY", "wayland-0", 1);
    CHECK(!tr_x11_active());
    unsetenv("WAYLAND_DISPLAY");
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    CHECK(!tr_x11_active());

    double scroll = 0;
    CHECK(tr_x11_wheel_clicks(&scroll, 30) == 0);
    CHECK(tr_x11_wheel_clicks(&scroll, 30) == 1);
    CHECK(tr_x11_wheel_clicks(&scroll, -20) == 0 && scroll == -20);
    CHECK(tr_x11_button(0) == 1 && tr_x11_button(4) == 9 && tr_x11_button(5) == 0);
    uint8_t frame[4] = {100, 100, 100, 0};
    const uint32_t cursor[] = {0, 0x80808080};
    tr_x11_blend_cursor(frame, 1, 1, 4, cursor, 2, 1, -1, 0);
    CHECK(frame[0] == 178 && frame[1] == 178 && frame[2] == 178);

    return 0;
}
