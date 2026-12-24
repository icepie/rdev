#include "tr_panel_internal.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool load_sym(void *handle, void *dst_fn_ptr, const char *name) {
    void *sym = dlsym(handle, name);
    if (!sym) return false;
    memcpy(dst_fn_ptr, &sym, sizeof(sym));
    return true;
}

bool tr_panel_gfx_load(tr_gfx_t *g) {
    memset(g, 0, sizeof(*g));
    g->h_cairo = dlopen("libcairo.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (!g->h_cairo) {
        return false;
    }

    bool ok = true;
    ok &= load_sym(g->h_cairo, &g->image_surface_create, "cairo_image_surface_create");
    ok &= load_sym(g->h_cairo, &g->image_surface_create_for_data, "cairo_image_surface_create_for_data");
    ok &= load_sym(g->h_cairo, &g->surface_destroy, "cairo_surface_destroy");
    ok &= load_sym(g->h_cairo, &g->surface_flush, "cairo_surface_flush");
    ok &= load_sym(g->h_cairo, &g->surface_write_to_png, "cairo_surface_write_to_png");
    ok &= load_sym(g->h_cairo, &g->create, "cairo_create");
    ok &= load_sym(g->h_cairo, &g->destroy, "cairo_destroy");
    ok &= load_sym(g->h_cairo, &g->save, "cairo_save");
    ok &= load_sym(g->h_cairo, &g->restore, "cairo_restore");
    ok &= load_sym(g->h_cairo, &g->scale, "cairo_scale");
    ok &= load_sym(g->h_cairo, &g->translate, "cairo_translate");
    ok &= load_sym(g->h_cairo, &g->set_source_rgba, "cairo_set_source_rgba");
    ok &= load_sym(g->h_cairo, &g->set_source_rgb, "cairo_set_source_rgb");
    ok &= load_sym(g->h_cairo, &g->pattern_create_linear, "cairo_pattern_create_linear");
    ok &= load_sym(g->h_cairo, &g->pattern_add_color_stop_rgba, "cairo_pattern_add_color_stop_rgba");
    ok &= load_sym(g->h_cairo, &g->set_source, "cairo_set_source");
    ok &= load_sym(g->h_cairo, &g->pattern_destroy, "cairo_pattern_destroy");
    ok &= load_sym(g->h_cairo, &g->set_line_width, "cairo_set_line_width");
    ok &= load_sym(g->h_cairo, &g->set_line_cap, "cairo_set_line_cap");
    ok &= load_sym(g->h_cairo, &g->set_line_join, "cairo_set_line_join");
    ok &= load_sym(g->h_cairo, &g->set_antialias, "cairo_set_antialias");
    ok &= load_sym(g->h_cairo, &g->new_path, "cairo_new_path");
    ok &= load_sym(g->h_cairo, &g->new_sub_path, "cairo_new_sub_path");
    ok &= load_sym(g->h_cairo, &g->close_path, "cairo_close_path");
    ok &= load_sym(g->h_cairo, &g->move_to, "cairo_move_to");
    ok &= load_sym(g->h_cairo, &g->line_to, "cairo_line_to");
    ok &= load_sym(g->h_cairo, &g->arc, "cairo_arc");
    ok &= load_sym(g->h_cairo, &g->rectangle, "cairo_rectangle");
    ok &= load_sym(g->h_cairo, &g->fill, "cairo_fill");
    ok &= load_sym(g->h_cairo, &g->fill_preserve, "cairo_fill_preserve");
    ok &= load_sym(g->h_cairo, &g->stroke, "cairo_stroke");
    ok &= load_sym(g->h_cairo, &g->clip, "cairo_clip");
    ok &= load_sym(g->h_cairo, &g->paint, "cairo_paint");
    ok &= load_sym(g->h_cairo, &g->select_font_face, "cairo_select_font_face");
    ok &= load_sym(g->h_cairo, &g->set_font_size, "cairo_set_font_size");
    ok &= load_sym(g->h_cairo, &g->show_text, "cairo_show_text");
    ok &= load_sym(g->h_cairo, &g->text_extents, "cairo_text_extents");
    if (!ok) {
        dlclose(g->h_cairo);
        g->h_cairo = NULL;
        return false;
    }

    /* Optional PangoCairo text rendering and ellipsis */
    g->h_pangocairo = dlopen("libpangocairo-1.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    g->h_pango = dlopen("libpango-1.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    g->h_gobject = dlopen("libgobject-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (g->h_pangocairo && g->h_pango && g->h_gobject) {
        bool pok = true;
        pok &= load_sym(g->h_pangocairo, &g->pango_cairo_create_layout, "pango_cairo_create_layout");
        pok &= load_sym(g->h_pangocairo, &g->pango_cairo_show_layout, "pango_cairo_show_layout");
        pok &= load_sym(g->h_pango, &g->pango_font_description_new, "pango_font_description_new");
        pok &= load_sym(g->h_pango, &g->pango_font_description_free, "pango_font_description_free");
        pok &= load_sym(g->h_pango, &g->pango_font_description_set_family, "pango_font_description_set_family");
        pok &= load_sym(g->h_pango, &g->pango_font_description_set_weight, "pango_font_description_set_weight");
        pok &= load_sym(g->h_pango, &g->pango_font_description_set_absolute_size, "pango_font_description_set_absolute_size");
        pok &= load_sym(g->h_pango, &g->pango_layout_set_font_description, "pango_layout_set_font_description");
        pok &= load_sym(g->h_pango, &g->pango_layout_set_text, "pango_layout_set_text");
        pok &= load_sym(g->h_pango, &g->pango_layout_set_width, "pango_layout_set_width");
        (void)load_sym(g->h_pango, &g->pango_layout_set_wrap, "pango_layout_set_wrap");
        pok &= load_sym(g->h_pango, &g->pango_layout_set_ellipsize, "pango_layout_set_ellipsize");
        pok &= load_sym(g->h_pango, &g->pango_layout_set_alignment, "pango_layout_set_alignment");
        pok &= load_sym(g->h_pango, &g->pango_layout_set_single_paragraph_mode, "pango_layout_set_single_paragraph_mode");
        pok &= load_sym(g->h_pango, &g->pango_layout_get_pixel_size, "pango_layout_get_pixel_size");
        pok &= load_sym(g->h_gobject, &g->g_object_unref, "g_object_unref");
        g->has_pango = pok;
    }

    /* Optional libwayland-cursor for hand/default pointer feedback */
    g->h_wlcursor = dlopen("libwayland-cursor.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (g->h_wlcursor) {
        bool cok = true;
        cok &= load_sym(g->h_wlcursor, &g->wl_cursor_theme_load, "wl_cursor_theme_load");
        cok &= load_sym(g->h_wlcursor, &g->wl_cursor_theme_destroy, "wl_cursor_theme_destroy");
        cok &= load_sym(g->h_wlcursor, &g->wl_cursor_theme_get_cursor, "wl_cursor_theme_get_cursor");
        cok &= load_sym(g->h_wlcursor, &g->wl_cursor_image_get_buffer, "wl_cursor_image_get_buffer");
        g->has_wlcursor = cok;
    }

    return true;
}

void tr_panel_gfx_unload(tr_gfx_t *g) {
    if (g->h_wlcursor) dlclose(g->h_wlcursor);
    if (g->h_pangocairo) dlclose(g->h_pangocairo);
    if (g->h_pango) dlclose(g->h_pango);
    if (g->h_gobject) dlclose(g->h_gobject);
    if (g->h_cairo) dlclose(g->h_cairo);
    memset(g, 0, sizeof(*g));
}

int tr_panel_render_preview(const tr_panel_config_t *cfg) {
    if (!cfg || !cfg->render_preview_path || !cfg->render_preview_path[0]) {
        fprintf(stderr, "Missing output path for --render-preview\n");
        return 1;
    }

    tr_gfx_t gfx;
    if (!tr_panel_gfx_load(&gfx)) {
        fprintf(stderr, "Cannot render preview: libcairo.so.2 is not installed.\n");
        return 1;
    }

    int scale = (cfg->preview_scale >= 1 && cfg->preview_scale <= 4) ? cfg->preview_scale : 2;
    int w = TR_PANEL_DEFAULT_W;
    int h = TR_PANEL_DEFAULT_H;

    tr_omarchy_theme_t theme;
    tr_panel_load_theme(cfg->theme_path, &theme);
    if (cfg->theme_path && cfg->theme_path[0] && !theme.detected) {
        fprintf(stderr, "Warning: failed to parse theme file '%s', using default dark palette.\n",
                cfg->theme_path);
    }

    tr_palette_t pal;
    tr_panel_build_palette(&theme, &pal);

    tr_panel_state_t st;
    tr_panel_populate_preview_state(&st);
    tr_panel_apply_preview_update_sheet(&st, cfg->preview_update_sheet);
    const char *shadow_env = getenv("TAILREMOTE_PREVIEW_SHADOW");
    if (shadow_env && shadow_env[0] && shadow_env[0] != '0') {
        st.shadow_pad = TR_SHADOW_PAD;
    }

    tr_layout_t layout;
    tr_panel_compute_layout(w, h, &st, &layout);

    int surf_w = w + 2 * st.shadow_pad;
    int surf_h = h + 2 * st.shadow_pad;
    cairo_surface_t *surf = gfx.image_surface_create(TR_CAIRO_FORMAT_ARGB32, surf_w * scale, surf_h * scale);
    if (!surf) {
        tr_panel_gfx_unload(&gfx);
        fprintf(stderr, "Failed to allocate Cairo image surface.\n");
        return 1;
    }
    cairo_t *cr = gfx.create(surf);
    if (!cr) {
        gfx.surface_destroy(surf);
        tr_panel_gfx_unload(&gfx);
        return 1;
    }

    tr_hit_t none = { TR_HIT_NONE, -1 };
    tr_panel_render(&gfx, cr, (double)scale, (double)scale, &layout, &pal, &st, 0.0, none, none, tr_panel_monotonic_ms());
    gfx.surface_flush(surf);

    int status = gfx.surface_write_to_png(surf, cfg->render_preview_path);
    gfx.destroy(cr);
    gfx.surface_destroy(surf);
    tr_panel_gfx_unload(&gfx);

    if (status != TR_CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "Failed to write preview PNG to %s (cairo status=%d)\n",
                cfg->render_preview_path, status);
        return 1;
    }
    printf("Rendered %dx%d (%dx HiDPI) preview -> %s (theme: %s)\n",
           w * scale, h * scale, scale, cfg->render_preview_path,
           pal.omarchy_detected ? pal.theme_name : "TailRemote Dark");
    return 0;
}

static uint64_t fuzz_next(uint64_t *s) {
    uint64_t x = *s ? *s : 0x9e3779b97f4a7c15ULL;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    return (*s = x) * 0x2545F4914F6CDD1DULL;
}

static void fuzz_click_rect(tr_wl_panel_t *p, tr_rect_t r) {
    if (r.w <= 0.0 || r.h <= 0.0) return;
    double pad = (double)p->state.shadow_pad;
    tr_panel_inject_pointer_motion(p, r.x + r.w * 0.5 + pad, r.y + r.h * 0.5 + pad);
    tr_panel_inject_pointer_button(p, true);
    tr_panel_inject_pointer_button(p, false);
}

void tr_panel_fuzz_step(tr_wl_panel_t *p, uint64_t *rng) {
    uint64_t r = fuzz_next(rng);
    switch (r % 10U) {
    case 0:
        tr_panel_inject_pointer_motion(
            p,
            (double)(fuzz_next(rng) % (uint64_t)(p->width > 0 ? p->width : 1)),
            (double)(fuzz_next(rng) % (uint64_t)(p->height > 0 ? p->height : 1)));
        break;
    case 1:
        tr_panel_inject_pointer_motion(
            p,
            p->layout.close_btn.x + p->layout.close_btn.w * 0.5,
            p->layout.close_btn.y + p->layout.close_btn.h * 0.5);
        tr_panel_inject_pointer_button(p, true);
        tr_panel_inject_pointer_motion(p, 0.0, 0.0);
        tr_panel_inject_pointer_button(p, false);
        break;
    case 2: fuzz_click_rect(p, (r & 16U) ? p->layout.tab_direct : p->layout.tab_tailscale); break;
    case 3:
        if (p->state.share_tab != TR_TAB_DIRECT) fuzz_click_rect(p, p->layout.tab_direct);
        fuzz_click_rect(p, p->layout.direct_toggle);
        break;
    case 4: {
        if (p->state.share_tab != TR_TAB_DIRECT) fuzz_click_rect(p, p->layout.tab_direct);
        if (!p->state.direct_enabled) fuzz_click_rect(p, p->layout.direct_toggle);
        if (p->state.direct_enabled) {
            tr_rect_t t[5] = { p->layout.direct_copy, p->layout.direct_qr,
                               p->layout.direct_rotate, p->layout.direct_addr,
                               p->layout.direct_port_pill };
            uint64_t pick = fuzz_next(rng) % 5U;
            fuzz_click_rect(p, t[pick]);
            if (pick == 4U && p->state.port_editing) {
                tr_panel_inject_keyboard_key(p, TR_KEY_BACKSPACE);
                tr_panel_inject_keyboard_key(p, TR_KEY_1 + (uint32_t)(fuzz_next(rng) % 8U));
                tr_panel_inject_keyboard_key(p, (r & 32U) ? TR_KEY_ENTER : TR_KEY_ESC);
            }
        }
        break;
    }
    case 5:
        if (p->state.share_tab != TR_TAB_TAILSCALE) fuzz_click_rect(p, p->layout.tab_tailscale);
        fuzz_click_rect(p, (r & 16U) ? p->layout.copy_btn : p->layout.qr_badge);
        break;
    case 6:
        tr_panel_inject_pointer_axis(
            p, ((r & 16U) ? 1.0 : -1.0) * (double)(12 + (fuzz_next(rng) % 48U)));
        break;
    case 7:
        if (p->state.peer_count > 0) {
            tr_rect_t row = tr_panel_peer_row_rect(&p->layout, (size_t)(fuzz_next(rng) % p->state.peer_count), p->scroll_y);
            if (row.y >= p->layout.peers_card.y && row.y + row.h <= p->layout.peers_card.y + p->layout.peers_card.h) {
                tr_rect_t btn = tr_panel_peer_action_btn_rect(&row);
                fuzz_click_rect(p, (r & 16U) ? tr_panel_peer_name_hit_rect(&row, &btn) : btn);
            }
        }
        break;
    case 8:
        fuzz_click_rect(p, (r & 16U) ? p->layout.footer_version : p->layout.launch_login_hit);
        break;
    default: {
        uint64_t sub = fuzz_next(rng) % 3U;
        if (sub == 0) {
            tr_panel_inject_toplevel_configure(
                p,
                TR_PANEL_MIN_W + (int)(fuzz_next(rng) % (uint64_t)(TR_PANEL_MAX_W - TR_PANEL_MIN_W + 1)),
                TR_PANEL_MIN_H + (int)(fuzz_next(rng) % (uint64_t)(TR_PANEL_MAX_H - TR_PANEL_MIN_H + 1)));
        } else if (sub == 1) {
            p->kbd_mods = 0x04U;
            tr_panel_inject_keyboard_key(p, TR_KEY_C);
            p->kbd_mods = 0;
        } else {
            tr_panel_inject_keyboard_key(p, TR_KEY_F5);
        }
        break;
    }
    }
}
