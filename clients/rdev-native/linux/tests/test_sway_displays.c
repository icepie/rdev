#include "capture/tr_capture_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void test_parse_sway_outputs_json(void) {
    const char *sample =
        "["
        "  {"
        "    \"name\": \"DP-1\","
        "    \"active\": true,"
        "    \"focused\": false,"
        "    \"rect\": {\"x\": 0, \"y\": 0, \"width\": 1920, \"height\": 1080},"
        "    \"current_mode\": {\"width\": 3840, \"height\": 2160, \"refresh\": 59997},"
        "    \"scale\": 2.0"
        "  },"
        "  {"
        "    \"name\": \"HDMI-A-1\","
        "    \"active\": false,"
        "    \"focused\": false,"
        "    \"rect\": {\"x\": 0, \"y\": 0, \"width\": 1920, \"height\": 1080},"
        "    \"current_mode\": {\"width\": 1920, \"height\": 1080, \"refresh\": 60000},"
        "    \"scale\": 1.0"
        "  },"
        "  {"
        "    \"name\": \"HEADLESS-1\","
        "    \"active\": true,"
        "    \"focused\": false,"
        "    \"rect\": {\"x\": 1920, \"y\": 0, \"width\": 1280, \"height\": 720},"
        "    \"current_mode\": {\"width\": 1280, \"height\": 720, \"refresh\": 0},"
        "    \"scale\": 1.0"
        "  },"
        "  {"
        "    \"name\": \"HEADLESS-2\","
        "    \"active\": true,"
        "    \"focused\": true,"
        "    \"rect\": {\"x\": 3200, \"y\": 0, \"width\": 393, \"height\": 852},"
        "    \"current_mode\": {\"width\": 1180, \"height\": 2556, \"refresh\": 60000},"
        "    \"scale\": 3.0"
        "  }"
        "]";

    tr_display_t out[8];
    int n = tr_capture_parse_sway_outputs_json(sample, strlen(sample), "HEADLESS-2", out, 8);
    CHECK(n == 3);

    CHECK(strcmp(out[0].id, "DP-1") == 0);
    CHECK(out[0].x == 0 && out[0].y == 0);
    CHECK(out[0].width == 3840 && out[0].height == 2160);
    CHECK(out[0].refresh_hz == 60);
    CHECK(fabsf(out[0].scale - 2.0f) < 0.01f);
    CHECK(!out[0].primary);
    CHECK(!out[0].headless);

    CHECK(strcmp(out[1].id, "HEADLESS-1") == 0);
    CHECK(out[1].x == 1920 && out[1].y == 0);
    CHECK(out[1].width == 1280 && out[1].height == 720);
    CHECK(out[1].refresh_hz == 0);
    CHECK(!out[1].primary);
    CHECK(!out[1].headless);

    CHECK(strcmp(out[2].id, "HEADLESS-2") == 0);
    CHECK(out[2].x == 3200 && out[2].y == 0);
    CHECK(out[2].width == 1180 && out[2].height == 2556);
    CHECK(out[2].refresh_hz == 60);
    CHECK(fabsf(out[2].scale - 3.0f) < 0.01f);
    CHECK(out[2].primary);
    CHECK(out[2].headless);

    n = tr_capture_parse_sway_outputs_json(sample, strlen(sample), NULL, out, 8);
    CHECK(n == 3);
    CHECK(!out[1].headless && !out[2].headless);

    const char *no_focus =
        "["
        "  {"
        "    \"name\": \"HEADLESS-1\","
        "    \"active\": true,"
        "    \"focused\": false,"
        "    \"rect\": {\"x\": 0, \"y\": 0, \"width\": 1280, \"height\": 720},"
        "    \"current_mode\": {\"width\": 2560, \"height\": 1440, \"refresh\": 120000},"
        "    \"scale\": 2.0"
        "  }"
        "]";
    n = tr_capture_parse_sway_outputs_json(no_focus, strlen(no_focus), "HEADLESS-1", out, 8);
    CHECK(n == 1);
    CHECK(strcmp(out[0].id, "HEADLESS-1") == 0);
    CHECK(out[0].refresh_hz == 120);
    CHECK(out[0].primary);
    CHECK(out[0].headless);

    CHECK(tr_capture_parse_sway_outputs_json("{}", 2, NULL, out, 8) == -1);
    CHECK(tr_capture_parse_sway_outputs_json(NULL, 0, NULL, out, 8) == -1);
    CHECK(tr_capture_parse_sway_outputs_json("[]", 2, NULL, out, 0) == -1);
}

int main(void) {
    test_parse_sway_outputs_json();
    printf("test_sway_displays: ok\n");
    return 0;
}
