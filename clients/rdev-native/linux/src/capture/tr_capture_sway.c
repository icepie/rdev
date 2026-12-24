#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_internal.h"
#include "tr_json.h"
#include "util/tr_hypr.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    TR_SWAYMSG_TIMEOUT_MS = 2000,
    TR_SWAYMSG_MAX_BYTES  = 1024 * 1024,
};

static pthread_mutex_t g_sway_vdisp_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_sway_vdisp_name[64] = {0};

static int run_swaymsg(const char *const argv[], char **out_buf, size_t *out_len) {
    return tr_hypr_ctl_run(argv, TR_SWAYMSG_TIMEOUT_MS, TR_SWAYMSG_MAX_BYTES, out_buf, out_len);
}

static void get_owned_vdisp(char *out, size_t cap) {
    pthread_mutex_lock(&g_sway_vdisp_mu);
    snprintf(out, cap, "%s", g_sway_vdisp_name);
    pthread_mutex_unlock(&g_sway_vdisp_mu);
}

static void set_owned_vdisp(const char *name) {
    pthread_mutex_lock(&g_sway_vdisp_mu);
    snprintf(g_sway_vdisp_name, sizeof(g_sway_vdisp_name), "%s", name ? name : "");
    pthread_mutex_unlock(&g_sway_vdisp_mu);
}

static bool has_output_name(const tr_display_t *list, int n, const char *name) {
    for (int i = 0; i < n; ++i) {
        if (strcmp(list[i].id, name) == 0) {
            return true;
        }
    }
    return false;
}

bool tr_capture_has_sway_sock(void) {
    const char *sock = getenv("SWAYSOCK");
    return sock != NULL && sock[0] != '\0';
}

bool tr_capture_sway_is_owned_headless(const char *display_id) {
    if (!display_id || !display_id[0]) {
        return false;
    }
    pthread_mutex_lock(&g_sway_vdisp_mu);
    bool match = g_sway_vdisp_name[0] != '\0' && strcmp(display_id, g_sway_vdisp_name) == 0;
    pthread_mutex_unlock(&g_sway_vdisp_mu);
    return match;
}

int tr_capture_parse_sway_outputs_json(const char *json, size_t json_len,
                                       const char *owned_headless,
                                       tr_display_t *out, int max_out) {
    if (!json || !out || max_out <= 0) {
        return -1;
    }
    tr_jv_t *root = tr_json_parse(json, json_len);
    if (!tr_jv_is_arr(root)) {
        tr_json_free(root);
        return -1;
    }

    int count = 0;
    bool any_primary = false;
    size_t n = tr_jv_len(root);
    for (size_t i = 0; i < n && count < max_out; ++i) {
        const tr_jv_t *m = tr_jv_at(root, i);
        if (!tr_jv_is_obj(m) || !tr_jv_bool(tr_jv_get(m, "active"), false)) {
            continue;
        }
        const char *mon_name = tr_jv_str(tr_jv_get(m, "name"), "");
        const char *mon_desc = tr_jv_str(tr_jv_get(m, "description"), "");
        const tr_jv_t *rect = tr_jv_get(m, "rect");
        const tr_jv_t *mode = tr_jv_get(m, "current_mode");

        tr_display_t disp;
        memset(&disp, 0, sizeof(disp));
        disp.x = (int32_t)tr_jv_i64(tr_jv_get(rect, "x"), 0);
        disp.y = (int32_t)tr_jv_i64(tr_jv_get(rect, "y"), 0);
        disp.width = (int32_t)tr_jv_i64(tr_jv_get(mode, "width"), 0);
        disp.height = (int32_t)tr_jv_i64(tr_jv_get(mode, "height"), 0);
        int64_t refresh_mhz = tr_jv_i64(tr_jv_get(mode, "refresh"), 0);
        disp.refresh_hz = refresh_mhz > 0 ? (int32_t)((refresh_mhz + 500) / 1000) : 0;
        float sc = (float)tr_jv_num(tr_jv_get(m, "scale"), 1.0);
        disp.scale = (sc > 0.0f) ? sc : 1.0f;
        disp.primary = tr_jv_bool(tr_jv_get(m, "focused"), false);

        if (mon_name[0] != '\0' && disp.width > 0 && disp.height > 0) {
            snprintf(disp.id, sizeof(disp.id), "%s", mon_name);
            snprintf(disp.name, sizeof(disp.name), "%s", mon_desc[0] ? mon_desc : mon_name);
            disp.headless = (owned_headless && owned_headless[0] &&
                             strcmp(mon_name, owned_headless) == 0);
            if (disp.primary) {
                any_primary = true;
            }
            out[count++] = disp;
        }
    }

    if (count > 0 && !any_primary) {
        out[0].primary = true;
    }

    tr_json_free(root);
    return count;
}

int tr_capture_sway_list_displays(tr_display_t *out, int max_out) {
    const char *argv[] = {"swaymsg", "-t", "get_outputs", NULL};
    char *json = NULL;
    size_t json_len = 0;
    if (run_swaymsg(argv, &json, &json_len) != 0 || !json) {
        free(json);
        return -1;
    }
    char owned[64];
    get_owned_vdisp(owned, sizeof(owned));
    int count = tr_capture_parse_sway_outputs_json(json, json_len, owned, out, max_out);
    free(json);
    return count;
}

int tr_capture_sway_ensure_headless(int width, int height, int fps, float scale,
                                    char *out_name, size_t out_cap, bool *out_created) {
    tr_display_t before[TR_MAX_OUTPUTS];
    int before_n = tr_capture_sway_list_displays(before, TR_MAX_OUTPUTS);
    if (before_n < 0) {
        return -1;
    }

    char owned[64];
    get_owned_vdisp(owned, sizeof(owned));

    char mon_name[64] = {0};
    bool exists = false;
    if (owned[0] && has_output_name(before, before_n, owned)) {
        snprintf(mon_name, sizeof(mon_name), "%s", owned);
        exists = true;
    } else if (owned[0]) {
        set_owned_vdisp("");
    }

    if (!exists) {
        const char *create_argv[] = {"swaymsg", "create_output", NULL};
        if (run_swaymsg(create_argv, NULL, NULL) != 0) {
            fprintf(stderr, "[capture] swaymsg create_output failed\n");
            return -1;
        }
        tr_display_t after[TR_MAX_OUTPUTS];
        for (int attempt = 0; attempt < 10 && !mon_name[0]; ++attempt) {
            int after_n = tr_capture_sway_list_displays(after, TR_MAX_OUTPUTS);
            for (int i = 0; i < after_n; ++i) {
                if (strncmp(after[i].id, "HEADLESS-", 9) == 0 &&
                    !has_output_name(before, before_n, after[i].id)) {
                    snprintf(mon_name, sizeof(mon_name), "%s", after[i].id);
                    break;
                }
            }
            if (!mon_name[0]) {
                usleep(20000);
            }
        }
        if (!mon_name[0]) {
            fprintf(stderr, "[capture] swaymsg create_output produced no new HEADLESS output\n");
            return -1;
        }
        set_owned_vdisp(mon_name);
    }

    char mode_arg[64];
    char scale_arg[32];
    snprintf(mode_arg, sizeof(mode_arg), "%dx%d@%dHz", width, height, fps);
    snprintf(scale_arg, sizeof(scale_arg), "%.2f", (double)scale);
    const char *mode_argv[] = {
        "swaymsg", "output", mon_name, "mode", mode_arg, "scale", scale_arg, NULL
    };
    if (run_swaymsg(mode_argv, NULL, NULL) != 0) {
        fprintf(stderr, "[capture] swaymsg output %s mode %s scale %s failed\n",
                mon_name, mode_arg, scale_arg);
        if (!exists) {
            (void)tr_capture_sway_remove_headless(mon_name);
        }
        return -1;
    }

    tr_display_t list[TR_MAX_OUTPUTS];
    for (int attempt = 0; attempt < 20; ++attempt) {
        int n = tr_capture_sway_list_displays(list, TR_MAX_OUTPUTS);
        for (int i = 0; i < n; ++i) {
            float ds = list[i].scale - scale;
            if (strcmp(list[i].id, mon_name) == 0 &&
                list[i].width == width && list[i].height == height &&
                ds > -0.05f && ds < 0.05f) {
                if (out_name && out_cap > 0) {
                    snprintf(out_name, out_cap, "%s", mon_name);
                }
                if (out_created) *out_created = !exists;
                return 0;
            }
        }
        usleep(50000);
    }

    fprintf(stderr, "[capture] timed out waiting for %s %dx%d@%.2f\n",
            mon_name, width, height, (double)scale);
    if (!exists) {
        (void)tr_capture_sway_remove_headless(mon_name);
    }
    return -1;
}

int tr_capture_sway_remove_headless(const char *name) {
    char owned[64];
    get_owned_vdisp(owned, sizeof(owned));
    if (!owned[0]) {
        return -1;
    }
    if (name && name[0] && strcmp(name, "virtual") != 0 && strcmp(name, owned) != 0) {
        return -1;
    }
    const char *argv[] = {"swaymsg", "output", owned, "unplug", NULL};
    int rc = run_swaymsg(argv, NULL, NULL);
    if (rc == 0) {
        pthread_mutex_lock(&g_sway_vdisp_mu);
        if (strcmp(g_sway_vdisp_name, owned) == 0) {
            g_sway_vdisp_name[0] = '\0';
        }
        pthread_mutex_unlock(&g_sway_vdisp_mu);
    }
    return rc;
}

void tr_capture_sway_wake_dpms(void) {
    const char *argv[] = {"swaymsg", "output", "*", "power", "on", NULL};
    (void)run_swaymsg(argv, NULL, NULL);
}
