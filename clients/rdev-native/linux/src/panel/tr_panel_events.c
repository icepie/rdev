#include "tr_panel_internal.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#endif

#include <math.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#ifndef BTN_LEFT
#define BTN_LEFT 0x110
#endif

static bool hit_is_interactive(tr_hit_t h) {
    return h.kind != TR_HIT_NONE && h.kind != TR_HIT_HEADER_DRAG &&
           h.kind != TR_HIT_UPDATE_SHEET_CARD && h.kind != TR_HIT_UPDATE_SHEET_BACKDROP;
}

static bool hit_equal(tr_hit_t a, tr_hit_t b) {
    return a.kind == b.kind && a.peer_index == b.peer_index;
}

static int desired_cursor_scale(const tr_wl_panel_t *p) {
    int s = (p->scale_120 > 0) ? (int)((p->scale_120 + 119U) / 120U) : p->scale;
    if (s < 1) s = 1;
    if (s > 4) s = 4;
    return s;
}

int tr_panel_cursor_applied_scale(uint32_t img_w, uint32_t img_h, int desired_scale) {
    if (desired_scale <= 1 || img_w == 0 || img_h == 0) return 1;
    if (desired_scale > 4) desired_scale = 4;
    if ((img_w % (uint32_t)desired_scale) == 0 && (img_h % (uint32_t)desired_scale) == 0) {
        return desired_scale;
    }
    return 1;
}

static void update_cursor_shape(tr_wl_panel_t *p, bool pointer_hand) {
    if (!p->pointer || !p->gfx.has_wlcursor || !p->cursor_surface) {
        return;
    }
    int cs = desired_cursor_scale(p);
    bool scale_changed = false;
    if ((!p->cursor_theme || p->cursor_scale != cs) && p->shm) {
        struct wl_cursor_theme *next = p->gfx.wl_cursor_theme_load(NULL, 24 * cs, p->shm);
        if (next) {
            if (p->cursor_theme) p->gfx.wl_cursor_theme_destroy(p->cursor_theme);
            p->cursor_theme = next;
            p->cursor_scale = cs;
            scale_changed = true;
        }
    }
    if (!p->cursor_theme) return;
    if (!scale_changed && p->cursor_is_pointer == pointer_hand) {
        return;
    }
    p->cursor_is_pointer = pointer_hand;
    const char *name = pointer_hand ? "pointer" : "default";
    struct wl_cursor *cur = p->gfx.wl_cursor_theme_get_cursor(p->cursor_theme, name);
    if (!cur && pointer_hand) {
        cur = p->gfx.wl_cursor_theme_get_cursor(p->cursor_theme, "hand2");
    }
    if (!cur && !pointer_hand) {
        cur = p->gfx.wl_cursor_theme_get_cursor(p->cursor_theme, "left_ptr");
    }
    if (!cur || cur->image_count == 0) return;

    struct wl_cursor_image *img = cur->images[0];
    struct wl_buffer *buf = p->gfx.wl_cursor_image_get_buffer(img);
    if (!buf) return;

    int active_cs = tr_panel_cursor_applied_scale(img->width, img->height,
                                                  p->cursor_scale > 0 ? p->cursor_scale : 1);
    wl_surface_set_buffer_scale(p->cursor_surface, active_cs);
    wl_pointer_set_cursor(p->pointer, p->pointer_enter_serial, p->cursor_surface,
                          (int32_t)img->hotspot_x / active_cs,
                          (int32_t)img->hotspot_y / active_cs);
    wl_surface_attach(p->cursor_surface, buf, 0, 0);
    wl_surface_damage(p->cursor_surface, 0, 0,
                      (int32_t)(img->width / (uint32_t)active_cs),
                      (int32_t)(img->height / (uint32_t)active_cs));
    wl_surface_commit(p->cursor_surface);
}

void tr_panel_compute_buffer_size(int logical_w, int logical_h,
                                  int int_scale, uint32_t scale_120,
                                  bool has_viewport,
                                  int *out_phys_w, int *out_phys_h,
                                  double *out_sx, double *out_sy,
                                  bool *out_use_viewport) {
    if (logical_w < 1) logical_w = 1;
    if (logical_h < 1) logical_h = 1;
    if (int_scale < 1) int_scale = 1;
    if (int_scale > 4) int_scale = 4;

    if (scale_120 > 0 && has_viewport) {
        uint32_t s120 = scale_120 > 480U ? 480U : scale_120;
        int pw = (int)(((uint64_t)logical_w * (uint64_t)s120 + 60ULL) / 120ULL);
        int ph = (int)(((uint64_t)logical_h * (uint64_t)s120 + 60ULL) / 120ULL);
        if (pw < 1) pw = 1;
        if (ph < 1) ph = 1;
        if (out_phys_w) *out_phys_w = pw;
        if (out_phys_h) *out_phys_h = ph;
        if (out_sx) *out_sx = (double)pw / (double)logical_w;
        if (out_sy) *out_sy = (double)ph / (double)logical_h;
        if (out_use_viewport) *out_use_viewport = true;
        return;
    }

    int pw = logical_w * int_scale;
    int ph = logical_h * int_scale;
    if (out_phys_w) *out_phys_w = pw;
    if (out_phys_h) *out_phys_h = ph;
    if (out_sx) *out_sx = (double)int_scale;
    if (out_sy) *out_sy = (double)int_scale;
    if (out_use_viewport) *out_use_viewport = false;
}

#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
static void on_fractional_preferred_scale(void *data,
                                          struct wp_fractional_scale_v1 *fs,
                                          uint32_t scale) {
    (void)fs;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    if (scale == 0) return;
    if (scale > 480U) scale = 480U;
    if (p->scale_120 != scale) {
        p->scale_120 = scale;
        p->dirty = true;
        if (p->ptr_inside) {
            update_cursor_shape(p, hit_is_interactive(p->hovered));
        }
    }
}

static const struct wp_fractional_scale_v1_listener g_fractional_scale_listener = {
    .preferred_scale = on_fractional_preferred_scale,
};
#endif

void tr_panel_fractional_attach(tr_wl_panel_t *p) {
#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
    if (!p || !p->surface || !p->fractional_scale_mgr || !p->viewporter) return;
    p->viewport = wp_viewporter_get_viewport(p->viewporter, p->surface);
    p->fractional_scale = wp_fractional_scale_manager_v1_get_fractional_scale(
        p->fractional_scale_mgr, p->surface);
    if (p->viewport && p->fractional_scale) {
        wp_fractional_scale_v1_add_listener(p->fractional_scale, &g_fractional_scale_listener, p);
    } else {
        tr_panel_fractional_detach(p);
    }
#else
    (void)p;
#endif
}

void tr_panel_fractional_detach(tr_wl_panel_t *p) {
    if (!p) return;
#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
    if (p->fractional_scale) {
        wp_fractional_scale_v1_destroy(p->fractional_scale);
        p->fractional_scale = NULL;
    }
    if (p->viewport) {
        wp_viewport_destroy(p->viewport);
        p->viewport = NULL;
    }
#endif
    p->scale_120 = 0;
}

void tr_panel_fractional_disconnect(tr_wl_panel_t *p) {
    if (!p) return;
#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
    if (p->fractional_scale_mgr) {
        wp_fractional_scale_manager_v1_destroy(p->fractional_scale_mgr);
        p->fractional_scale_mgr = NULL;
    }
    if (p->viewporter) {
        wp_viewporter_destroy(p->viewporter);
        p->viewporter = NULL;
    }
#endif
}

void tr_panel_apply_surface_scale(tr_wl_panel_t *p, bool use_viewport) {
    if (!p || !p->surface) return;
#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
    if (use_viewport && p->viewport) {
        int pad = p->state.shadow_pad;
        wl_surface_set_buffer_scale(p->surface, 1);
        wp_viewport_set_destination(p->viewport, p->width + 2 * pad, p->height + 2 * pad);
        return;
    }
#else
    (void)use_viewport;
#endif
    wl_surface_set_buffer_scale(p->surface, p->scale);
}

static void on_xdg_wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener g_wm_base_listener = {
    .ping = on_xdg_wm_base_ping,
};

static void on_xdg_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial) {
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    xdg_surface_ack_configure(surface, serial);
    if (p->has_pending_decoration_mode) {
        bool ssd = (p->pending_decoration_mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
        p->has_pending_decoration_mode = false;
        if (p->state.server_decorations != ssd) {
            p->state.server_decorations = ssd;
            if (ssd) {
                if (p->hovered.kind == TR_HIT_CLOSE_BTN || p->hovered.kind == TR_HIT_HEADER_DRAG) {
                    p->hovered = (tr_hit_t){ TR_HIT_NONE, -1 };
                }
                if (p->pressed.kind == TR_HIT_CLOSE_BTN || p->pressed.kind == TR_HIT_HEADER_DRAG) {
                    p->pressed = (tr_hit_t){ TR_HIT_NONE, -1 };
                }
            }
            tr_panel_relayout(p);
        }
    }
    p->configured = true;
    p->dirty = true;
}

const struct xdg_surface_listener tr_panel_xdg_surface_listener = {
    .configure = on_xdg_surface_configure,
};

void tr_panel_sync_size_limits(tr_wl_panel_t *p) {
    if (!p) return;
    int pw = TR_PANEL_DEFAULT_W, ph = TR_PANEL_DEFAULT_H;
    tr_panel_preferred_size(&p->state, &pw, &ph);
    if (pw == p->pref_w && ph == p->pref_h) return;
    p->pref_w = pw;
    p->pref_h = ph;
    if (p->xdg_toplevel) {
        xdg_toplevel_set_min_size(p->xdg_toplevel, pw, ph);
        xdg_toplevel_set_max_size(p->xdg_toplevel, pw, ph);
    }
    if (!p->compositor_sized) {
        p->width = pw;
        p->height = ph;
    }
}

static bool toplevel_states_constrained(struct wl_array *states) {
    if (!states) return false;
    uint32_t *s;
    wl_array_for_each(s, states) {
        switch (*s) {
        case XDG_TOPLEVEL_STATE_MAXIMIZED:
        case XDG_TOPLEVEL_STATE_FULLSCREEN:
        case XDG_TOPLEVEL_STATE_TILED_LEFT:
        case XDG_TOPLEVEL_STATE_TILED_RIGHT:
        case XDG_TOPLEVEL_STATE_TILED_TOP:
        case XDG_TOPLEVEL_STATE_TILED_BOTTOM:
            return true;
        default:
            break;
        }
    }
    return false;
}

static void on_xdg_toplevel_configure(void *data, struct xdg_toplevel *toplevel,
                                      int32_t width, int32_t height, struct wl_array *states) {
    (void)toplevel;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    bool was_cs = p->compositor_sized;
    if (width > 0 || height > 0) {
        int nw = p->width;
        int nh = p->height;
        if (width > 0) {
            nw = (width < TR_PANEL_MIN_W) ? TR_PANEL_MIN_W : (width > 4096 ? 4096 : width);
        }
        if (height > 0) {
            nh = (height < TR_PANEL_MIN_H) ? TR_PANEL_MIN_H : (height > 4096 ? 4096 : height);
        }
        p->compositor_sized = toplevel_states_constrained(states) ||
                              (width > TR_PANEL_MAX_W || height > TR_PANEL_MAX_H);
        if (nw != p->width || nh != p->height || p->compositor_sized != was_cs) {
            p->width = nw;
            p->height = nh;
            tr_panel_relayout(p);
        }
    } else {
        p->compositor_sized = false;
        if (p->pref_w > 0 && p->pref_h > 0 &&
            (p->width != p->pref_w || p->height != p->pref_h || was_cs)) {
            p->width = p->pref_w;
            p->height = p->pref_h;
            tr_panel_relayout(p);
        }
    }
}

static void on_xdg_toplevel_close(void *data, struct xdg_toplevel *toplevel) {
    (void)toplevel;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    p->running = false;
}

const struct xdg_toplevel_listener tr_panel_xdg_toplevel_listener = {
    .configure = on_xdg_toplevel_configure,
    .close = on_xdg_toplevel_close,
};

static void on_toplevel_decoration_configure(void *data,
                                             struct zxdg_toplevel_decoration_v1 *decoration,
                                             uint32_t mode) {
    (void)decoration;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    p->pending_decoration_mode = mode;
    p->has_pending_decoration_mode = true;
}

const struct zxdg_toplevel_decoration_v1_listener tr_panel_decoration_listener = {
    .configure = on_toplevel_decoration_configure,
};

static void on_output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y,
                               int32_t pw, int32_t ph, int32_t sub,
                               const char *mk, const char *md, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)mk; (void)md; (void)tr;
}
static void on_output_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {
    (void)d; (void)o; (void)f; (void)w; (void)h; (void)r;
}
static void on_output_done(void *d, struct wl_output *o) { (void)d; (void)o; }

static void on_output_scale(void *data, struct wl_output *output, int32_t factor) {
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    if (factor < 1) factor = 1;
    if (factor > 4) factor = 4;
    for (size_t i = 0; i < p->output_count; ++i) {
        if (p->outputs[i].output == output) {
            p->outputs[i].scale = factor;
            break;
        }
    }
    if (factor > p->scale) {
        p->scale = factor;
        p->dirty = true;
    }
}

static const struct wl_output_listener g_output_listener = {
    .geometry = on_output_geometry,
    .mode = on_output_mode,
    .done = on_output_done,
    .scale = on_output_scale,
};

static void on_surface_enter(void *data, struct wl_surface *surface, struct wl_output *output) {
    (void)surface;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    for (size_t i = 0; i < p->output_count; ++i) {
        if (p->outputs[i].output == output && p->outputs[i].scale >= 1) {
            if (p->scale != p->outputs[i].scale) {
                p->scale = p->outputs[i].scale;
                p->dirty = true;
            }
            break;
        }
    }
}

static void on_surface_leave(void *data, struct wl_surface *surface, struct wl_output *output) {
    (void)data; (void)surface; (void)output;
}

const struct wl_surface_listener tr_panel_surface_listener = {
    .enter = on_surface_enter,
    .leave = on_surface_leave,
};

static void on_pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)pointer; (void)surface;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    p->pointer_enter_serial = serial;
    p->ptr_inside = true;
    p->ptr_x = wl_fixed_to_double(sx) - (double)p->state.shadow_pad;
    p->ptr_y = wl_fixed_to_double(sy) - (double)p->state.shadow_pad;
    p->hovered = tr_panel_hit_test(&p->layout, &p->state, p->scroll_y, p->ptr_x, p->ptr_y);
    p->cursor_is_pointer = !hit_is_interactive(p->hovered); /* force update */
    update_cursor_shape(p, hit_is_interactive(p->hovered));
    p->dirty = true;
}

static void on_pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface) {
    (void)pointer; (void)serial; (void)surface;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    p->ptr_inside = false;
    p->hovered = (tr_hit_t){ TR_HIT_NONE, -1 };
    p->pressed = (tr_hit_t){ TR_HIT_NONE, -1 };
    p->dirty = true;
}

static void on_pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time,
                              wl_fixed_t sx, wl_fixed_t sy) {
    (void)pointer; (void)time;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    p->ptr_x = wl_fixed_to_double(sx) - (double)p->state.shadow_pad;
    p->ptr_y = wl_fixed_to_double(sy) - (double)p->state.shadow_pad;
    tr_hit_t nh = tr_panel_hit_test(&p->layout, &p->state, p->scroll_y, p->ptr_x, p->ptr_y);
    if (!hit_equal(nh, p->hovered)) {
        p->hovered = nh;
        update_cursor_shape(p, hit_is_interactive(nh));
        p->dirty = true;
    }
}

static void on_pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial,
                              uint32_t time, uint32_t button, uint32_t state) {
    (void)pointer; (void)time;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    if (button != BTN_LEFT) return;

    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        tr_hit_t h = tr_panel_hit_test(&p->layout, &p->state, p->scroll_y, p->ptr_x, p->ptr_y);
        if (h.kind == TR_HIT_HEADER_DRAG && p->xdg_toplevel && p->seat) {
            xdg_toplevel_move(p->xdg_toplevel, p->seat, serial);
            return;
        }
        p->pressed = h;
        p->dirty = true;
    } else if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        tr_hit_t h = tr_panel_hit_test(&p->layout, &p->state, p->scroll_y, p->ptr_x, p->ptr_y);
        tr_hit_t was = p->pressed;
        p->pressed = (tr_hit_t){ TR_HIT_NONE, -1 };
        if (hit_equal(h, was) && h.kind != TR_HIT_NONE) {
            tr_panel_handle_click(p, h);
        }
        p->dirty = true;
    }
}

static void on_pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time,
                            uint32_t axis, wl_fixed_t value) {
    (void)pointer; (void)time;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    double delta = wl_fixed_to_double(value) * 2.2;
    double max_sc = tr_panel_max_peers_scroll(&p->layout, p->state.peer_count);
    double ns = p->scroll_y + delta;
    if (ns < 0.0) ns = 0.0;
    if (ns > max_sc) ns = max_sc;
    if (fabs(ns - p->scroll_y) > 0.25) {
        p->scroll_y = ns;
        p->hovered = tr_panel_hit_test(&p->layout, &p->state, p->scroll_y, p->ptr_x, p->ptr_y);
        p->dirty = true;
    }
}

static void on_pointer_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void on_pointer_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void on_pointer_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void on_pointer_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }

static const struct wl_pointer_listener g_pointer_listener = {
    .enter = on_pointer_enter,
    .leave = on_pointer_leave,
    .motion = on_pointer_motion,
    .button = on_pointer_button,
    .axis = on_pointer_axis,
    .frame = on_pointer_frame,
    .axis_source = on_pointer_axis_source,
    .axis_stop = on_pointer_axis_stop,
    .axis_discrete = on_pointer_axis_discrete,
};

static void on_keyboard_keymap(void *data, struct wl_keyboard *kbd, uint32_t format,
                               int32_t fd, uint32_t size) {
    (void)data; (void)kbd; (void)format; (void)size;
    if (fd >= 0) close(fd);
}

static void on_keyboard_enter(void *data, struct wl_keyboard *kbd, uint32_t serial,
                              struct wl_surface *surface, struct wl_array *keys) {
    (void)data; (void)kbd; (void)serial; (void)surface; (void)keys;
}

static void on_keyboard_leave(void *data, struct wl_keyboard *kbd, uint32_t serial,
                              struct wl_surface *surface) {
    (void)kbd; (void)serial; (void)surface;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    p->kbd_mods = 0;
}

static void on_keyboard_modifiers(void *data, struct wl_keyboard *kbd, uint32_t serial,
                                  uint32_t depressed, uint32_t latched, uint32_t locked,
                                  uint32_t group) {
    (void)kbd; (void)serial; (void)latched; (void)locked; (void)group;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    p->kbd_mods = depressed;
}

static int keycode_to_digit(uint32_t key) {
    if (key >= TR_KEY_1 && key <= TR_KEY_9) return (int)(key - TR_KEY_1 + 1);
    if (key == TR_KEY_0 || key == TR_KEY_KP0) return 0;
    if (key >= TR_KEY_KP1 && key <= TR_KEY_KP3) return (int)(key - TR_KEY_KP1 + 1);
    if (key >= TR_KEY_KP4 && key <= TR_KEY_KP6) return (int)(key - TR_KEY_KP4 + 4);
    if (key >= TR_KEY_KP7 && key <= TR_KEY_KP9) return (int)(key - TR_KEY_KP7 + 7);
    return -1;
}

static void on_keyboard_key(void *data, struct wl_keyboard *kbd, uint32_t serial,
                            uint32_t time, uint32_t key, uint32_t state) {
    (void)kbd; (void)serial; (void)time;
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;

    if (p->state.port_editing) {
        if (key == TR_KEY_ESC) {
            p->state.port_editing = false;
            p->state.port_err = false;
            p->dirty = true;
            return;
        }
        if (key == TR_KEY_ENTER || key == TR_KEY_KPENTER) {
            tr_panel_action_commit_port_edit(p);
            return;
        }
        if (key == TR_KEY_BACKSPACE) {
            size_t len = strlen(p->state.port_buf);
            if (len > 0) {
                p->state.port_buf[len - 1] = '\0';
                p->state.port_err = false;
                p->dirty = true;
            }
            return;
        }
        int digit = keycode_to_digit(key);
        if (digit >= 0) {
            size_t len = strlen(p->state.port_buf);
            if (len < 5) {
                p->state.port_buf[len] = (char)('0' + digit);
                p->state.port_buf[len + 1] = '\0';
                p->state.port_err = false;
                p->dirty = true;
            }
            return;
        }
    }

    /* Standard XKB modifier masks: Ctrl = bit 2 (0x4), Super/Meta = bit 6 (0x40) */
    bool ctrl_or_super = (p->kbd_mods & (0x04U | 0x40U)) != 0;

    if (key == TR_KEY_ESC) {
        if (p->state.update_sheet_open) {
            p->state.update_sheet_open = false;
            tr_panel_relayout(p);
        } else {
            p->running = false;
        }
    } else if (key == TR_KEY_C && ctrl_or_super) {
        if (p->state.share_tab == TR_TAB_DIRECT) {
            tr_panel_action_copy_direct_url(p);
        } else {
            tr_panel_action_copy_url(p);
        }
    } else if (key == TR_KEY_Q && ctrl_or_super) {
        p->running = false;
    } else if (key == TR_KEY_F5 || (key == TR_KEY_R && ctrl_or_super)) {
        if (p->cfg.fuzz_steps > 0) {
            tr_panel_refresh_live_state(&p->state, p->cfg.host_port, true);
            tr_panel_relayout(p);
        } else {
            tr_panel_start_refresh_async(p);
            tr_panel_start_peer_probe_async(p);
        }
        p->last_refresh_ms = tr_panel_monotonic_ms();
        tr_panel_show_toast(p, "Devices refreshed", 1400);
    }
}

static void on_keyboard_repeat_info(void *data, struct wl_keyboard *kbd, int32_t rate, int32_t delay) {
    (void)data; (void)kbd; (void)rate; (void)delay;
}

static const struct wl_keyboard_listener g_keyboard_listener = {
    .keymap = on_keyboard_keymap,
    .enter = on_keyboard_enter,
    .leave = on_keyboard_leave,
    .key = on_keyboard_key,
    .modifiers = on_keyboard_modifiers,
    .repeat_info = on_keyboard_repeat_info,
};

static void on_seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !p->pointer) {
        p->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(p->pointer, &g_pointer_listener, p);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && p->pointer) {
        wl_pointer_destroy(p->pointer);
        p->pointer = NULL;
    }

    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !p->keyboard) {
        p->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(p->keyboard, &g_keyboard_listener, p);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && p->keyboard) {
        wl_keyboard_destroy(p->keyboard);
        p->keyboard = NULL;
    }
}

static void on_seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener g_seat_listener = {
    .capabilities = on_seat_capabilities,
    .name = on_seat_name,
};

static void on_registry_global(void *data, struct wl_registry *reg, uint32_t name,
                               const char *iface, uint32_t version) {
    tr_wl_panel_t *p = (tr_wl_panel_t *)data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        uint32_t v = (version < 4) ? version : 4;
        p->compositor = (struct wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, v);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        p->shm = (struct wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        p->wm_base = (struct xdg_wm_base *)wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(p->wm_base, &g_wm_base_listener, p);
    } else if (strcmp(iface, zxdg_decoration_manager_v1_interface.name) == 0 && !p->decoration_mgr) {
        p->decoration_mgr = (struct zxdg_decoration_manager_v1 *)wl_registry_bind(
            reg, name, &zxdg_decoration_manager_v1_interface, 1);
#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
    } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0 && !p->fractional_scale_mgr) {
        p->fractional_scale_mgr = (struct wp_fractional_scale_manager_v1 *)wl_registry_bind(
            reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0 && !p->viewporter) {
        p->viewporter = (struct wp_viewporter *)wl_registry_bind(
            reg, name, &wp_viewporter_interface, 1);
#endif
    } else if (strcmp(iface, wl_seat_interface.name) == 0 && !p->seat) {
        uint32_t v = (version < 5) ? version : 5;
        p->seat = (struct wl_seat *)wl_registry_bind(reg, name, &wl_seat_interface, v);
        wl_seat_add_listener(p->seat, &g_seat_listener, p);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && p->output_count < 8) {
        uint32_t v = (version < 2) ? version : 2;
        struct wl_output *out = (struct wl_output *)wl_registry_bind(reg, name, &wl_output_interface, v);
        p->outputs[p->output_count].output = out;
        p->outputs[p->output_count].name = name;
        p->outputs[p->output_count].scale = 1;
        p->output_count++;
        wl_output_add_listener(out, &g_output_listener, p);
    }
}

static void on_registry_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

const struct wl_registry_listener tr_panel_registry_listener = {
    .global = on_registry_global,
    .global_remove = on_registry_remove,
};

void tr_panel_inject_pointer_motion(tr_wl_panel_t *p, double sx, double sy) {
    on_pointer_motion(p, p->pointer, 0, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
}

void tr_panel_inject_pointer_button(tr_wl_panel_t *p, bool pressed) {
    on_pointer_button(p, p->pointer, 0, 0, BTN_LEFT,
                      pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
}

void tr_panel_inject_pointer_axis(tr_wl_panel_t *p, double delta) {
    on_pointer_axis(p, p->pointer, 0, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(delta));
}

void tr_panel_inject_keyboard_key(tr_wl_panel_t *p, uint32_t key) {
    on_keyboard_key(p, p->keyboard, 0, 0, key, WL_KEYBOARD_KEY_STATE_PRESSED);
}

void tr_panel_inject_toplevel_configure(tr_wl_panel_t *p, int32_t width, int32_t height) {
    on_xdg_toplevel_configure(p, p->xdg_toplevel, width, height, NULL);
}
