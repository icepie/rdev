#include "tr_panel_view.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static tr_rgba_t craft_mix(tr_rgba_t a, tr_rgba_t b, double t) {
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return tr_panel_rgba_make(a.r + (b.r - a.r) * t,
                              a.g + (b.g - a.g) * t,
                              a.b + (b.b - a.b) * t,
                              a.a + (b.a - a.a) * t);
}

void tr_panel_draw_window_shadow(const tr_gfx_t *g, cairo_t *cr,
                                 double x, double y, double w, double h,
                                 double radius, const tr_palette_t *pal) {
    const int steps = 18;
    const double peak = pal->is_light ? 0.022 : 0.044;
    for (int i = steps; i >= 1; --i) {
        double t = (double)i / (double)steps;
        double spread = t * 27.0;
        double dy = 1.0 + t * 5.0;
        double a = peak * exp(-3.2 * t * t);
        tr_panel_path_rounded_rect(g, cr,
                                   x - spread, y - spread * 0.65 + dy,
                                   w + spread * 2.0, h + spread * 1.65,
                                   radius + spread * 0.55);
        g->set_source_rgba(cr, 0.0, 0.0, 0.0, a);
        g->fill(cr);
    }
    tr_panel_path_rounded_rect(g, cr, x - 0.5, y + 0.8, w + 1.0, h + 1.0, radius + 0.5);
    g->set_source_rgba(cr, 0.0, 0.0, 0.0, pal->is_light ? 0.055 : 0.12);
    g->fill(cr);
}

void tr_panel_fill_vgrad_rounded_rect(const tr_gfx_t *g, cairo_t *cr,
                                      double x, double y, double w, double h, double r,
                                      tr_rgba_t top, tr_rgba_t bot,
                                      tr_rgba_t stroke, double stroke_w) {
    tr_panel_path_rounded_rect(g, cr, x, y, w, h, r);
    if (g->pattern_create_linear && g->pattern_add_color_stop_rgba &&
        g->set_source && g->pattern_destroy) {
        cairo_pattern_t *pat = g->pattern_create_linear(x, y, x, y + h);
        if (pat) {
            g->pattern_add_color_stop_rgba(pat, 0.0, top.r, top.g, top.b, top.a);
            g->pattern_add_color_stop_rgba(pat, 1.0, bot.r, bot.g, bot.b, bot.a);
            g->save(cr);
            g->set_source(cr, pat);
            g->fill(cr);
            g->restore(cr);
            g->pattern_destroy(pat);
        } else {
            tr_panel_set_color(g, cr, bot);
            g->fill(cr);
        }
    } else {
        tr_panel_set_color(g, cr, bot);
        g->fill(cr);
    }

    if (stroke_w > 0.0 && stroke.a > 0.001) {
        g->new_path(cr);
        double half = stroke_w * 0.5;
        tr_panel_path_rounded_rect(g, cr, x + half, y + half, w - stroke_w, h - stroke_w,
                                   (r > half) ? (r - half) : 0.0);
        tr_panel_set_color(g, cr, stroke);
        g->set_line_width(cr, stroke_w);
        g->stroke(cr);
    }
}

void tr_panel_draw_top_specular(const tr_gfx_t *g, cairo_t *cr,
                                double x, double y, double w, double h,
                                double r, tr_rgba_t col) {
    if (col.a <= 0.001 || w <= 4.0 || h <= 4.0) return;
    g->save(cr);
    tr_panel_path_rounded_rect(g, cr, x + 0.5, y + 0.5, w - 1.0, h - 1.0,
                               (r > 0.5) ? (r - 0.5) : 0.0);
    g->clip(cr);
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.0);
    g->move_to(cr, x + 1.0, y + 1.0);
    g->line_to(cr, x + w - 1.0, y + 1.0);
    g->stroke(cr);
    g->restore(cr);
}

void tr_panel_draw_primary_btn_chrome(const tr_gfx_t *g, cairo_t *cr,
                                      tr_rect_t r, double radius,
                                      tr_rgba_t base_bg, const tr_palette_t *pal) {
    for (int i = 4; i >= 1; --i) {
        double spread = (double)i * 1.5;
        double oy = 0.8 + (double)i * 0.85;
        double a = (pal->is_light ? 0.055 : 0.085) / (double)i;
        tr_panel_path_rounded_rect(g, cr,
                                   r.x - spread * 0.65, r.y + oy,
                                   r.w + spread * 1.3, r.h + spread * 0.55,
                                   radius + spread * 0.4);
        tr_panel_set_color(g, cr, tr_panel_rgba_with_alpha(base_bg, a));
        g->fill(cr);
    }

    tr_rgba_t white = tr_panel_rgba_make(1.0, 1.0, 1.0, 1.0);
    tr_rgba_t black = tr_panel_rgba_make(0.0, 0.0, 0.0, 1.0);
    tr_rgba_t top_c = craft_mix(base_bg, black, pal->is_light ? 0.08 : 0.10);
    tr_rgba_t bot_c = craft_mix(base_bg, white, pal->is_light ? 0.08 : 0.10);
    tr_panel_fill_vgrad_rounded_rect(g, cr, r.x, r.y, r.w, r.h, radius,
                                     top_c, bot_c,
                                     tr_panel_rgba_make(1.0, 1.0, 1.0, 0.18), 1.0);
}

void tr_panel_draw_seg_control_bg(const tr_gfx_t *g, cairo_t *cr,
                                  tr_rect_t track, const tr_palette_t *pal) {
    tr_rgba_t top = pal->is_light
                        ? tr_panel_rgba_with_alpha(pal->fg, 0.085)
                        : tr_panel_rgba_make(0.0, 0.0, 0.0, 0.24);
    tr_rgba_t bot = pal->is_light
                        ? tr_panel_rgba_with_alpha(pal->fg, 0.035)
                        : tr_panel_rgba_with_alpha(pal->fg, 0.055);
    tr_panel_fill_vgrad_rounded_rect(g, cr, track.x, track.y, track.w, track.h, 8.0,
                                     top, bot, pal->border, 1.0);
}

void tr_panel_draw_seg_active_pill(const tr_gfx_t *g, cairo_t *cr,
                                   tr_rect_t pill, const tr_palette_t *pal) {
    for (int i = 2; i >= 1; --i) {
        double oy = (double)i * 0.9;
        double sp = (double)i * 0.7;
        double a = (pal->is_light ? 0.06 : 0.20) / (double)i;
        tr_panel_path_rounded_rect(g, cr, pill.x - sp * 0.3, pill.y + oy,
                                   pill.w + sp * 0.6, pill.h + sp * 0.2, 6.0 + sp * 0.2);
        g->set_source_rgba(cr, 0.0, 0.0, 0.0, a);
        g->fill(cr);
    }
    tr_rgba_t white = tr_panel_rgba_make(1.0, 1.0, 1.0, 1.0);
    tr_rgba_t top = pal->is_light
                        ? white
                        : craft_mix(pal->seg_active, white, 0.05);
    tr_rgba_t bot = pal->is_light
                        ? craft_mix(pal->seg_active, pal->bg, 0.16)
                        : pal->seg_active;
    tr_panel_fill_vgrad_rounded_rect(g, cr, pill.x, pill.y, pill.w, pill.h, 6.0,
                                     top, bot, pal->border, 1.0);
    tr_panel_draw_top_specular(g, cr, pill.x, pill.y, pill.w, pill.h, 6.0,
                               tr_panel_rgba_make(1.0, 1.0, 1.0, pal->is_light ? 0.85 : 0.14));
}

void tr_panel_draw_icon_update_arrow(const tr_gfx_t *g, cairo_t *cr,
                                     double cx, double cy, double r,
                                     tr_rgba_t circle_col, tr_rgba_t arrow_col) {
    tr_panel_draw_circle_dot(g, cr, cx, cy, r, circle_col);
    g->save(cr);
    tr_panel_set_color(g, cr, arrow_col);
    g->set_line_width(cr, r > 10.0 ? 2.0 : 1.6);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    g->set_line_join(cr, TR_CAIRO_LINE_JOIN_ROUND);
    double stem = r * 0.44;
    double wing = r * 0.34;
    g->move_to(cr, cx, cy + stem);
    g->line_to(cr, cx, cy - stem);
    g->move_to(cr, cx - wing, cy - stem + wing);
    g->line_to(cr, cx, cy - stem);
    g->line_to(cr, cx + wing, cy - stem + wing);
    g->stroke(cr);
    g->restore(cr);
}

static void draw_wrapped_text(const tr_gfx_t *g, cairo_t *cr, const char *text,
                              double x, double y, double w, double h,
                              const tr_text_style_t *st, tr_rgba_t color) {
    if (!text || !text[0] || w <= 4.0 || h <= 4.0) return;

    g->save(cr);
    g->rectangle(cr, x, y, w, h);
    g->clip(cr);

    if (g->has_pango) {
        PangoLayout *layout = g->pango_cairo_create_layout(cr);
        PangoFontDescription *desc = g->pango_font_description_new();
        g->pango_font_description_set_family(desc, st->family);
        g->pango_font_description_set_weight(desc, st->weight);
        g->pango_font_description_set_absolute_size(desc, st->size_px * (double)TR_PANGO_SCALE);
        g->pango_layout_set_font_description(layout, desc);
        g->pango_layout_set_single_paragraph_mode(layout, 0);
        g->pango_layout_set_width(layout, (int)(w * (double)TR_PANGO_SCALE));
        if (g->pango_layout_set_wrap) {
            g->pango_layout_set_wrap(layout, TR_PANGO_WRAP_WORD_CHAR);
        }
        g->pango_layout_set_alignment(layout, st->align);
        g->pango_layout_set_ellipsize(layout, TR_PANGO_ELLIPSIZE_NONE);
        g->pango_layout_set_text(layout, text, -1);

        tr_panel_set_color(g, cr, color);
        g->move_to(cr, floor(x + 0.5), floor(y + 0.5));
        g->pango_cairo_show_layout(cr, layout);

        g->pango_font_description_free(desc);
        g->g_object_unref(layout);
    } else {
        tr_panel_draw_text_box(g, cr, text, x, y, w, st->size_px * 1.4, st, color);
    }

    g->restore(cr);
}

void tr_panel_draw_update_sheet(const tr_gfx_t *g, cairo_t *cr,
                                const tr_layout_t *l, const tr_palette_t *pal,
                                const tr_panel_state_t *st,
                                tr_hit_t hovered, tr_hit_t pressed) {
    if (!st || !st->update_sheet_open) return;

    g->set_source_rgba(cr, 0.0, 0.0, 0.0, pal->is_light ? 0.28 : 0.56);
    g->rectangle(cr, 0.0, 0.0, (double)l->width, (double)l->height);
    g->fill(cr);

    tr_rect_t card = l->update_sheet_card;
    for (int i = 5; i >= 1; --i) {
        double sp = (double)i * 2.2;
        double dy = 2.0 + (double)i * 1.4;
        double a = (pal->is_light ? 0.05 : 0.11) / (double)i;
        tr_panel_path_rounded_rect(g, cr, card.x - sp * 0.5, card.y + dy,
                                   card.w + sp, card.h + sp * 0.5, (double)TR_CARD_RADIUS + sp * 0.3);
        g->set_source_rgba(cr, 0.0, 0.0, 0.0, a);
        g->fill(cr);
    }

    tr_rgba_t white = tr_panel_rgba_make(1.0, 1.0, 1.0, 1.0);
    tr_rgba_t top_c = pal->is_light ? white : craft_mix(pal->surface, white, 0.04);
    tr_rgba_t bot_c = pal->is_light ? craft_mix(pal->surface, pal->bg, 0.14) : pal->surface;
    tr_panel_fill_vgrad_rounded_rect(g, cr, card.x, card.y, card.w, card.h,
                                     (double)TR_CARD_RADIUS, top_c, bot_c,
                                     pal->border_strong, 1.0);
    tr_panel_draw_top_specular(g, cr, card.x, card.y, card.w, card.h, (double)TR_CARD_RADIUS,
                               tr_panel_rgba_make(1.0, 1.0, 1.0, pal->is_light ? 0.90 : 0.12));

    const tr_text_style_t f_title = { "Inter, Sans", 15.0, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_notes = { "Inter, Sans", 12.5, TR_PANGO_WEIGHT_NORMAL, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_NONE };
    const tr_text_style_t f_btn   = { "Inter, Sans", 12.5, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_CENTER, TR_PANGO_ELLIPSIZE_END };

    double pad = 18.0;
    double ix = card.x + pad + 10.0;
    double iy = card.y + pad + 11.0;
    tr_panel_draw_icon_update_arrow(g, cr, ix, iy, 10.0, pal->accent, pal->accent_fg);

    double tx = card.x + pad + 28.0;
    double tw = card.x + card.w - pad - tx;
    char title[96];
    snprintf(title, sizeof(title), "TailRemote v%s",
             st->update_latest[0] ? st->update_latest : TAILREMOTE_VERSION);
    tr_panel_draw_text_box(g, cr, title, tx, card.y + pad, tw, 22.0, &f_title, pal->fg);

    double div_y = card.y + pad + 31.5;
    tr_panel_draw_hline(g, cr, card.x + pad, card.x + card.w - pad, div_y, pal->divider);

    const char *notes = st->update_notes[0]
                            ? st->update_notes
                            : "A new version of TailRemote is ready to install.";
    double notes_y = div_y + 10.0;
    double notes_h = l->update_sheet_now_btn.y - notes_y - 12.0;
    draw_wrapped_text(g, cr, notes, card.x + pad, notes_y, card.w - 2.0 * pad, notes_h,
                      &f_notes, pal->fg_secondary);

    bool later_hot = (hovered.kind == TR_HIT_UPDATE_SHEET_LATER);
    bool later_prs = (pressed.kind == TR_HIT_UPDATE_SHEET_LATER);
    tr_panel_draw_secondary_btn(g, cr, l->update_sheet_later_btn, "Later",
                                false, later_hot, later_prs, &f_btn, pal);

    bool now_hot = (hovered.kind == TR_HIT_UPDATE_SHEET_NOW);
    bool now_prs = (pressed.kind == TR_HIT_UPDATE_SHEET_NOW);
    tr_rgba_t now_bg = now_prs ? pal->accent_press
                     : now_hot ? pal->accent_hover
                               : pal->accent;
    tr_panel_draw_primary_btn_chrome(g, cr, l->update_sheet_now_btn, 8.0, now_bg, pal);
    tr_panel_draw_text_box(g, cr, "Update Now",
                           l->update_sheet_now_btn.x, l->update_sheet_now_btn.y,
                           l->update_sheet_now_btn.w, l->update_sheet_now_btn.h,
                           &f_btn, pal->accent_fg);
}
