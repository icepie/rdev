#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_internal.h"
#ifdef TAILREMOTE_HAS_X11
#include "x11/tr_x11.h"
#endif
#include "tr_json.h"
#include "util/tr_hypr.h"
#include "xdg-output-unstable-v1-client-protocol.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <wayland-client.h>

enum {
    TR_HYPRCTL_TIMEOUT_MS = 2000,
    TR_HYPRCTL_MAX_BYTES  = 1024 * 1024,
};

static bool has_hyprland_sig(void) {
    const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    return sig != NULL && sig[0] != '\0';
}

bool tr_capture_supports_virtual_display(void) {
#ifdef TAILREMOTE_HAS_X11
    if (tr_x11_active()) return false;
#endif
    return has_hyprland_sig() || tr_capture_has_sway_sock();
}

static int run_hyprctl(const char *const argv[], char **out_buf, size_t *out_len) {
    return tr_hypr_ctl_run(argv, TR_HYPRCTL_TIMEOUT_MS, TR_HYPRCTL_MAX_BYTES, out_buf, out_len);
}

static int list_displays_hypr(tr_display_t *out, int max_out) {
    const char *argv[] = {"hyprctl", "-j", "monitors", NULL};
    char *json = NULL;
    size_t json_len = 0;
    if (run_hyprctl(argv, &json, &json_len) != 0 || !json) {
        free(json);
        return -1;
    }

    tr_jv_t *root = tr_json_parse(json, json_len);
    free(json);
    if (!tr_jv_is_arr(root)) {
        tr_json_free(root);
        return -1;
    }

    int count = 0;
    bool any_primary = false;
    size_t n = tr_jv_len(root);
    for (size_t i = 0; i < n && count < max_out; ++i) {
        const tr_jv_t *m = tr_jv_at(root, i);
        if (!tr_jv_is_obj(m)) {
            continue;
        }
        if (tr_jv_bool(tr_jv_get(m, "disabled"), false)) {
            continue;
        }

        const char *mon_name = tr_jv_str(tr_jv_get(m, "name"), "");
        const char *mon_desc = tr_jv_str(tr_jv_get(m, "description"), "");

        tr_display_t disp;
        memset(&disp, 0, sizeof(disp));
        disp.x = (int32_t)tr_jv_i64(tr_jv_get(m, "x"), 0);
        disp.y = (int32_t)tr_jv_i64(tr_jv_get(m, "y"), 0);
        disp.width = (int32_t)tr_jv_i64(tr_jv_get(m, "width"), 0);
        disp.height = (int32_t)tr_jv_i64(tr_jv_get(m, "height"), 0);
        disp.refresh_hz = (int32_t)lround(tr_jv_num(tr_jv_get(m, "refreshRate"), 0.0));
        disp.scale = (float)tr_jv_num(tr_jv_get(m, "scale"), 1.0);
        disp.primary = tr_jv_bool(tr_jv_get(m, "focused"), false);

        if (mon_name[0] != '\0' && disp.width > 0 && disp.height > 0) {
            snprintf(disp.id, sizeof(disp.id), "%s", mon_name);
            snprintf(disp.name, sizeof(disp.name), "%s",
                     mon_desc[0] ? mon_desc : mon_name);
            disp.headless = is_headless_display_id(mon_name);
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

typedef struct {
    struct wl_output      *output;
    struct zxdg_output_v1 *xdg_output;
    uint32_t               global_name;
    uint32_t               version;
    char                   name[64];
    char                   xdg_name[64];
    char                   description[128];
    char                   xdg_description[128];
    char                   make[64];
    char                   model[64];
    int32_t                geom_x;
    int32_t                geom_y;
    int32_t                transform;
    int32_t                mode_w;
    int32_t                mode_h;
    int32_t                refresh_hz;
    int32_t                int_scale;
    bool                   has_logical_pos;
    int32_t                logical_x;
    int32_t                logical_y;
    bool                   has_logical_size;
    int32_t                logical_w;
    int32_t                logical_h;
} wl_disp_entry_t;

typedef struct {
    struct zxdg_output_manager_v1 *xdg_mgr;
    wl_disp_entry_t                entries[TR_MAX_OUTPUTS];
    int                            count;
} wl_disp_probe_t;

static void disp_wl_geometry(void *data, struct wl_output *o, int32_t x, int32_t y,
                             int32_t pw, int32_t ph, int32_t subpixel,
                             const char *make, const char *model, int32_t transform) {
    (void)o; (void)pw; (void)ph; (void)subpixel;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    e->geom_x = x;
    e->geom_y = y;
    e->transform = transform;
    if (make) snprintf(e->make, sizeof(e->make), "%s", make);
    if (model) snprintf(e->model, sizeof(e->model), "%s", model);
}

static void disp_wl_mode(void *data, struct wl_output *o, uint32_t flags,
                         int32_t w, int32_t h, int32_t refresh) {
    (void)o;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        e->mode_w = w;
        e->mode_h = h;
        if (refresh > 0) {
            e->refresh_hz = (refresh + 500) / 1000;
        }
    }
}

static void disp_wl_done(void *data, struct wl_output *o) {
    (void)data; (void)o;
}

static void disp_wl_scale(void *data, struct wl_output *o, int32_t factor) {
    (void)o;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    if (factor > 0) {
        e->int_scale = factor;
    }
}

#ifdef WL_OUTPUT_NAME_SINCE_VERSION
static void disp_wl_name(void *data, struct wl_output *o, const char *name) {
    (void)o;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    if (name) {
        snprintf(e->name, sizeof(e->name), "%s", name);
    }
}

static void disp_wl_description(void *data, struct wl_output *o, const char *desc) {
    (void)o;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    if (desc) {
        snprintf(e->description, sizeof(e->description), "%s", desc);
    }
}
#endif

static const struct wl_output_listener k_disp_wl_output_listener = {
    .geometry    = disp_wl_geometry,
    .mode        = disp_wl_mode,
    .done        = disp_wl_done,
    .scale       = disp_wl_scale,
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
    .name        = disp_wl_name,
    .description = disp_wl_description,
#endif
};

static void disp_xdg_logical_position(void *data, struct zxdg_output_v1 *xo,
                                      int32_t x, int32_t y) {
    (void)xo;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    e->logical_x = x;
    e->logical_y = y;
    e->has_logical_pos = true;
}

static void disp_xdg_logical_size(void *data, struct zxdg_output_v1 *xo,
                                  int32_t w, int32_t h) {
    (void)xo;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    e->logical_w = w;
    e->logical_h = h;
    e->has_logical_size = true;
}

static void disp_xdg_done(void *data, struct zxdg_output_v1 *xo) {
    (void)data; (void)xo;
}

static void disp_xdg_name(void *data, struct zxdg_output_v1 *xo, const char *name) {
    (void)xo;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    if (name) {
        snprintf(e->xdg_name, sizeof(e->xdg_name), "%s", name);
    }
}

static void disp_xdg_description(void *data, struct zxdg_output_v1 *xo, const char *desc) {
    (void)xo;
    wl_disp_entry_t *e = (wl_disp_entry_t *)data;
    if (desc) {
        snprintf(e->xdg_description, sizeof(e->xdg_description), "%s", desc);
    }
}

static const struct zxdg_output_v1_listener k_disp_xdg_output_listener = {
    .logical_position = disp_xdg_logical_position,
    .logical_size     = disp_xdg_logical_size,
    .done             = disp_xdg_done,
    .name             = disp_xdg_name,
    .description      = disp_xdg_description,
};

static void disp_registry_global(void *data, struct wl_registry *reg,
                                 uint32_t name, const char *iface, uint32_t version) {
    wl_disp_probe_t *probe = (wl_disp_probe_t *)data;
    if (strcmp(iface, wl_output_interface.name) == 0) {
        if (probe->count < TR_MAX_OUTPUTS) {
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
            uint32_t max_ver = 4u;
#else
            uint32_t max_ver = 3u;
#endif
            uint32_t bind_ver = version < max_ver ? version : max_ver;
            wl_disp_entry_t *e = &probe->entries[probe->count++];
            memset(e, 0, sizeof(*e));
            e->global_name = name;
            e->version = bind_ver;
            e->int_scale = 1;
            e->output = (struct wl_output *)
                wl_registry_bind(reg, name, &wl_output_interface, bind_ver);
            if (e->output) {
                wl_output_add_listener(e->output, &k_disp_wl_output_listener, e);
            }
        }
    } else if (strcmp(iface, zxdg_output_manager_v1_interface.name) == 0 && !probe->xdg_mgr) {
        uint32_t bind_ver = version < 3u ? version : 3u;
        probe->xdg_mgr = (struct zxdg_output_manager_v1 *)
            wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, bind_ver);
    }
}

static void disp_registry_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener k_disp_registry_listener = {
    .global        = disp_registry_global,
    .global_remove = disp_registry_global_remove,
};

static int list_displays_wayland(tr_display_t *out, int max_out) {
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) {
        return -1;
    }

    wl_disp_probe_t probe;
    memset(&probe, 0, sizeof(probe));

    int count = -1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    if (!reg) {
        wl_display_disconnect(dpy);
        return -1;
    }
    wl_registry_add_listener(reg, &k_disp_registry_listener, &probe);

    if (wl_display_roundtrip(dpy) < 0) {
        goto cleanup;
    }

    if (probe.xdg_mgr) {
        for (int i = 0; i < probe.count; ++i) {
            wl_disp_entry_t *e = &probe.entries[i];
            if (!e->output) continue;
            e->xdg_output = zxdg_output_manager_v1_get_xdg_output(probe.xdg_mgr, e->output);
            if (e->xdg_output) {
                zxdg_output_v1_add_listener(e->xdg_output, &k_disp_xdg_output_listener, e);
            }
        }
    }

    if (wl_display_roundtrip(dpy) < 0) {
        goto cleanup;
    }

    count = 0;
    for (int i = 0; i < probe.count && count < max_out; ++i) {
        const wl_disp_entry_t *e = &probe.entries[i];
        bool rotated = (e->transform == WL_OUTPUT_TRANSFORM_90 ||
                        e->transform == WL_OUTPUT_TRANSFORM_270 ||
                        e->transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 ||
                        e->transform == WL_OUTPUT_TRANSFORM_FLIPPED_270);
        int32_t phys_w = rotated ? e->mode_h : e->mode_w;
        int32_t phys_h = rotated ? e->mode_w : e->mode_h;
        float scale = (e->int_scale > 0) ? (float)e->int_scale : 1.0f;

        if (phys_w <= 0 || phys_h <= 0) {
            if (e->has_logical_size && e->logical_w > 0 && e->logical_h > 0) {
                phys_w = (int32_t)lroundf((float)e->logical_w * scale);
                phys_h = (int32_t)lroundf((float)e->logical_h * scale);
            } else {
                continue;
            }
        } else if (e->has_logical_size && e->logical_w > 0 && e->logical_h > 0) {
            float sx = (float)phys_w / (float)e->logical_w;
            if (sx > 0.1f) {
                scale = sx;
            }
        }

        tr_display_t disp;
        memset(&disp, 0, sizeof(disp));
        const char *id = e->name[0] ? e->name : e->xdg_name;
        if (tr_portal_virtual_matches_output(id)) continue;
        if (id[0]) {
            snprintf(disp.id, sizeof(disp.id), "%s", id);
        } else {
            snprintf(disp.id, sizeof(disp.id), "wl_output-%u", e->global_name);
        }

        const char *desc = e->description[0] ? e->description : e->xdg_description;
        if (desc[0]) {
            snprintf(disp.name, sizeof(disp.name), "%s", desc);
        } else if (e->make[0] && e->model[0]) {
            snprintf(disp.name, sizeof(disp.name), "%s %s", e->make, e->model);
        } else if (e->model[0]) {
            snprintf(disp.name, sizeof(disp.name), "%s", e->model);
        } else if (e->make[0]) {
            snprintf(disp.name, sizeof(disp.name), "%s", e->make);
        } else {
            snprintf(disp.name, sizeof(disp.name), "%s", disp.id);
        }

        disp.x = e->has_logical_pos ? e->logical_x : e->geom_x;
        disp.y = e->has_logical_pos ? e->logical_y : e->geom_y;
        disp.width = phys_w;
        disp.height = phys_h;
        disp.refresh_hz = e->refresh_hz;
        disp.scale = scale;
        disp.primary = (count == 0);
        disp.headless = is_headless_display_id(disp.id);
        out[count++] = disp;
    }

cleanup:
    for (int i = 0; i < probe.count; ++i) {
        if (probe.entries[i].xdg_output) {
            zxdg_output_v1_destroy(probe.entries[i].xdg_output);
        }
        if (probe.entries[i].output) {
            if (probe.entries[i].version >= 3u) {
                wl_output_release(probe.entries[i].output);
            } else {
                wl_output_destroy(probe.entries[i].output);
            }
        }
    }
    if (probe.xdg_mgr) {
        zxdg_output_manager_v1_destroy(probe.xdg_mgr);
    }
    wl_registry_destroy(reg);
    wl_display_disconnect(dpy);
    return count;
}

int tr_capture_list_displays(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) {
        return -1;
    }
#ifdef TAILREMOTE_HAS_X11
    if (tr_x11_active()) return tr_x11_list_displays(out, max_out);
#endif
    if (has_hyprland_sig()) {
        int n = list_displays_hypr(out, max_out);
        if (n >= 0) {
            return n;
        }
    } else if (tr_capture_has_sway_sock()) {
        int n = tr_capture_sway_list_displays(out, max_out);
        if (n >= 0) {
            return n;
        }
    }
    int n = list_displays_wayland(out, max_out);
    if (n >= 0 && n < max_out && tr_capture_detect_backend() == TR_CAPTURE_BACKEND_PORTAL) {
        int32_t vw = 0, vh = 0, vfps = 60;
        float vscale = 1.0f;
        if (tr_portal_virtual_get_display(&vw, &vh, &vfps, &vscale)) {
            tr_display_t vdisp;
            memset(&vdisp, 0, sizeof(vdisp));
            snprintf(vdisp.id, sizeof(vdisp.id), "VIRTUAL-1");
            snprintf(vdisp.name, sizeof(vdisp.name), "VIRTUAL-1");
            vdisp.width = vw;
            vdisp.height = vh;
            vdisp.refresh_hz = vfps;
            vdisp.scale = vscale;
            vdisp.primary = (n == 0);
            vdisp.headless = true;
            out[n++] = vdisp;
        }
    }
    return n;
}

int tr_capture_ensure_headless(int width, int height, int fps, float scale,
                               char *out_name, size_t out_cap, bool *out_created) {
    if (out_created) *out_created = false;
    if (width <= 0)  width = 1920;
    if (height <= 0) height = 1080;
    if (fps <= 0)    fps = 60;
    if (scale <= 0.0f) scale = 1.0f;

    if (!has_hyprland_sig()) {
        if (tr_capture_has_sway_sock()) {
            return tr_capture_sway_ensure_headless(width, height, fps, scale,
                                                   out_name, out_cap, out_created);
        }
        if (tr_capture_detect_backend() == TR_CAPTURE_BACKEND_PORTAL) {
            return tr_portal_virtual_ensure(width, height, fps, scale,
                                            out_name, out_cap, out_created);
        }
        return -1;
    }

    const char *mon_name = "TAILREMOTE";
    tr_display_t list[TR_MAX_OUTPUTS];
    int n = list_displays_hypr(list, TR_MAX_OUTPUTS);
    if (n < 0) {
        return -1;
    }
    bool exists = false;
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i].id, mon_name) == 0) {
            exists = true;
            break;
        }
    }

    if (!exists) {
        const char *create_argv[] = {"hyprctl", "output", "create", "headless", "TAILREMOTE", NULL};
        if (run_hyprctl(create_argv, NULL, NULL) != 0) {
            fprintf(stderr, "[capture] hyprctl output create headless TAILREMOTE failed\n");
            return -1;
        }
    }

    char rule[128];
    snprintf(rule, sizeof(rule), "%s,%dx%d@%d,auto,%.2f",
             mon_name, width, height, fps, (double)scale);
    const char *mode_argv[] = {"hyprctl", "keyword", "monitor", rule, NULL};
    char *mode_out = NULL;
    size_t mode_out_len = 0;
    int mode_rc = run_hyprctl(mode_argv, &mode_out, &mode_out_len);
    bool need_lua = (mode_rc != 0) ||
                    (mode_out && strstr(mode_out, "unknown request") != NULL);
    free(mode_out);

    if (need_lua) {
        char lua_expr[256];
        snprintf(lua_expr, sizeof(lua_expr),
                 "hl.monitor({output = \"%s\", mode = \"%dx%d@%d\", position = \"auto\", scale = %.2f})",
                 mon_name, width, height, fps, (double)scale);
        const char *eval_argv[] = {"hyprctl", "eval", lua_expr, NULL};
        if (run_hyprctl(eval_argv, NULL, NULL) != 0) {
            fprintf(stderr, "[capture] hyprctl eval '%s' failed\n", lua_expr);
            if (!exists) {
                (void)tr_capture_remove_headless(mon_name);
            }
            return -1;
        }
    }

    /* Wait up to 1s for Hyprland to publish the headless output with the requested mode */
    for (int attempt = 0; attempt < 20; attempt++) {
        n = list_displays_hypr(list, TR_MAX_OUTPUTS);
        for (int i = 0; i < n; i++) {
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
        (void)tr_capture_remove_headless(mon_name);
    }
    return -1;
}

int tr_capture_remove_headless(const char *name) {
    if (has_hyprland_sig()) {
        const char *target = (name && name[0]) ? name : "TAILREMOTE";
        const char *argv[] = {"hyprctl", "output", "remove", target, NULL};
        return run_hyprctl(argv, NULL, NULL);
    }
    if (tr_capture_has_sway_sock()) {
        return tr_capture_sway_remove_headless(name);
    }
    if (tr_capture_detect_backend() == TR_CAPTURE_BACKEND_PORTAL) {
        return tr_portal_virtual_remove(name);
    }
    return -1;
}

static bool json_has_dpms_off(const char *json, size_t json_len) {
    tr_jv_t *root = tr_json_parse(json, json_len);
    if (!tr_jv_is_arr(root)) {
        tr_json_free(root);
        return false;
    }

    bool any_off = false;
    size_t n = tr_jv_len(root);
    for (size_t i = 0; i < n; ++i) {
        const tr_jv_t *m = tr_jv_at(root, i);
        if (!tr_jv_is_obj(m)) {
            continue;
        }
        const tr_jv_t *dpms = tr_jv_get(m, "dpmsStatus");
        if ((tr_jv_is_bool(dpms) && !tr_jv_bool(dpms, true)) ||
            (tr_jv_is_num(dpms) && tr_jv_i64(dpms, 1) == 0)) {
            any_off = true;
            break;
        }
    }
    tr_json_free(root);
    return any_off;
}

void tr_capture_wake_dpms(void) {
#ifdef TAILREMOTE_HAS_X11
    if (tr_x11_active()) {
        tr_x11_wake_dpms();
        return;
    }
#endif
    if (!has_hyprland_sig()) {
        if (tr_capture_has_sway_sock()) {
            tr_capture_sway_wake_dpms();
        }
        return;
    }
    const char *argv_mon[] = {"hyprctl", "-j", "monitors", NULL};
    char *json = NULL;
    size_t json_len = 0;
    if (run_hyprctl(argv_mon, &json, &json_len) == 0 && json) {
        bool any_off = json_has_dpms_off(json, json_len);
        free(json);
        if (!any_off) {
            return;
        }
    } else {
        free(json);
    }

    const char *argv_lua[] = {"hyprctl", "dispatch", "hl.dsp.dpms(\"on\")", NULL};
    if (run_hyprctl(argv_lua, NULL, NULL) == 0) {
        return;
    }
    const char *argv_legacy[] = {"hyprctl", "dispatch", "dpms", "on", NULL};
    (void)run_hyprctl(argv_legacy, NULL, NULL);
}

static pthread_mutex_t g_cursor_hide_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_cursor_hide_refs = 0;

static void hypr_set_cursor_invisible(bool invisible) {
    if (!has_hyprland_sig()) {
        return;
    }
    const char *kw_argv[] = {"hyprctl", "keyword", "cursor:invisible",
                             invisible ? "true" : "false", NULL};
    char *kw_out = NULL;
    size_t kw_out_len = 0;
    int kw_rc = run_hyprctl(kw_argv, &kw_out, &kw_out_len);
    bool need_lua = (kw_rc != 0) ||
                    (kw_out && strstr(kw_out, "unknown request") != NULL);
    free(kw_out);

    if (need_lua) {
        const char *eval_argv[] = {
            "hyprctl", "eval",
            invisible ? "hl.config({cursor = {invisible = true}})"
                      : "hl.config({cursor = {invisible = false}})",
            NULL
        };
        (void)run_hyprctl(eval_argv, NULL, NULL);
    }
}

static void tr_hypr_headless_cursor_hide_acquire_locked(tr_capture_t *cap) {
    if (!cap->cursor_hidden_acquired) {
        cap->cursor_hidden_acquired = true;
        if (g_cursor_hide_refs++ == 0) {
            hypr_set_cursor_invisible(true);
        }
    }
}

static void tr_hypr_headless_cursor_hide_release_locked(tr_capture_t *cap) {
    if (cap->cursor_hidden_acquired) {
        cap->cursor_hidden_acquired = false;
        if (g_cursor_hide_refs > 0 && --g_cursor_hide_refs == 0) {
            hypr_set_cursor_invisible(false);
        }
    }
}

void tr_capture_release_cursor_hide(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    pthread_mutex_lock(&g_cursor_hide_mu);
    tr_hypr_headless_cursor_hide_release_locked(cap);
    pthread_mutex_unlock(&g_cursor_hide_mu);
}

void tr_capture_sync_cursor_hide(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    pthread_mutex_lock(&g_cursor_hide_mu);
    bool want_hide = atomic_load(&cap->active) &&
                     atomic_load(&cap->is_headless) &&
                     !atomic_load(&cap->show_cursor);
    if (want_hide) {
        tr_hypr_headless_cursor_hide_acquire_locked(cap);
    } else {
        tr_hypr_headless_cursor_hide_release_locked(cap);
    }
    pthread_mutex_unlock(&g_cursor_hide_mu);
}
