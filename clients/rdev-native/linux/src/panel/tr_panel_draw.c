#include "tr_panel_view.h"

#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

void tr_panel_set_color(const tr_gfx_t *g, cairo_t *cr, tr_rgba_t c) {
    g->set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

void tr_panel_path_rounded_rect(const tr_gfx_t *g, cairo_t *cr,
                                double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    if (r < 0.0) r = 0.0;
    g->new_sub_path(cr);
    g->arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    g->arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    g->arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    g->arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    g->close_path(cr);
}

void tr_panel_fill_stroke_rounded_rect(const tr_gfx_t *g, cairo_t *cr,
                                       double x, double y, double w, double h, double r,
                                       tr_rgba_t fill, tr_rgba_t stroke, double stroke_w) {
    tr_panel_path_rounded_rect(g, cr, x, y, w, h, r);
    if (fill.a > 0.001) {
        tr_panel_set_color(g, cr, fill);
        if (stroke_w > 0.0 && stroke.a > 0.001) {
            g->fill_preserve(cr);
        } else {
            g->fill(cr);
            return;
        }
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

static void draw_card_shadow(const tr_gfx_t *g, cairo_t *cr,
                             tr_rect_t r, double radius, const tr_palette_t *pal) {
    tr_rgba_t shadow = pal->shadow;
    if (shadow.a <= 0.001) return;
    int layers = pal->is_light ? 4 : 3;
    for (int i = layers; i >= 1; --i) {
        double spread = (double)i * (pal->is_light ? 1.8 : 1.6);
        double oy = (double)i * (pal->is_light ? 1.2 : 1.0);
        double a = shadow.a * ((pal->is_light ? 0.24 : 0.18) / (double)i);
        tr_panel_path_rounded_rect(g, cr, r.x - spread * 0.35, r.y + oy,
                                   r.w + spread * 0.7, r.h + spread * 0.35, radius + spread * 0.25);
        tr_panel_set_color(g, cr, tr_panel_rgba_with_alpha(shadow, a));
        g->fill(cr);
    }
}

void tr_panel_draw_card(const tr_gfx_t *g, cairo_t *cr, tr_rect_t r, const tr_palette_t *pal) {
    draw_card_shadow(g, cr, r, (double)TR_CARD_RADIUS, pal);
    tr_rgba_t top_c = pal->is_light
                          ? tr_panel_rgba_make(1.0, 1.0, 1.0, 1.0)
                          : tr_panel_rgba_make(fmin(1.0, pal->surface.r + 0.018),
                                               fmin(1.0, pal->surface.g + 0.018),
                                               fmin(1.0, pal->surface.b + 0.022),
                                               pal->surface.a);
    tr_rgba_t bot_c = pal->is_light
                          ? tr_panel_rgba_make(pal->surface.r * 0.992,
                                               pal->surface.g * 0.994,
                                               pal->surface.b * 0.998,
                                               pal->surface.a)
                          : pal->surface;
    tr_panel_fill_vgrad_rounded_rect(g, cr, r.x, r.y, r.w, r.h, (double)TR_CARD_RADIUS,
                                     top_c, bot_c, pal->border, 1.0);
    tr_panel_draw_top_specular(g, cr, r.x, r.y, r.w, r.h, (double)TR_CARD_RADIUS,
                               tr_panel_rgba_make(1.0, 1.0, 1.0, pal->is_light ? 0.85 : 0.08));
}

void tr_panel_draw_hline(const tr_gfx_t *g, cairo_t *cr,
                         double x1, double x2, double y, tr_rgba_t col) {
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.0);
    g->move_to(cr, x1, y);
    g->line_to(cr, x2, y);
    g->stroke(cr);
}

void tr_panel_draw_circle_dot(const tr_gfx_t *g, cairo_t *cr,
                              double cx, double cy, double r, tr_rgba_t col) {
    g->new_sub_path(cr);
    g->arc(cr, cx, cy, r, 0.0, 2.0 * M_PI);
    tr_panel_set_color(g, cr, col);
    g->fill(cr);
}

void tr_panel_measure_text(const tr_gfx_t *g, cairo_t *cr, const char *text,
                           const tr_text_style_t *st, double max_w,
                           double *out_w, double *out_h) {
    if (!text || !text[0]) {
        if (out_w) *out_w = 0;
        if (out_h) *out_h = st->size_px;
        return;
    }
    if (g->has_pango) {
        PangoLayout *layout = g->pango_cairo_create_layout(cr);
        PangoFontDescription *desc = g->pango_font_description_new();
        g->pango_font_description_set_family(desc, st->family);
        g->pango_font_description_set_weight(desc, st->weight);
        g->pango_font_description_set_absolute_size(desc, st->size_px * (double)TR_PANGO_SCALE);
        g->pango_layout_set_font_description(layout, desc);
        g->pango_layout_set_single_paragraph_mode(layout, 1);
        if (max_w > 0.0) {
            g->pango_layout_set_width(layout, (int)(max_w * (double)TR_PANGO_SCALE));
            g->pango_layout_set_ellipsize(layout, st->ellipsize);
        }
        g->pango_layout_set_text(layout, text, -1);
        int pw = 0, ph = 0;
        g->pango_layout_get_pixel_size(layout, &pw, &ph);
        if (out_w) *out_w = (double)pw;
        if (out_h) *out_h = (double)ph;
        g->pango_font_description_free(desc);
        g->g_object_unref(layout);
    } else {
        g->select_font_face(cr, st->family, TR_CAIRO_FONT_SLANT_NORMAL,
                            st->weight >= TR_PANGO_WEIGHT_SEMIBOLD
                                ? TR_CAIRO_FONT_WEIGHT_BOLD
                                : TR_CAIRO_FONT_WEIGHT_NORMAL);
        g->set_font_size(cr, st->size_px);
        cairo_text_extents_t ext;
        g->text_extents(cr, text, &ext);
        if (out_w) *out_w = (max_w > 0.0 && ext.x_advance > max_w) ? max_w : ext.x_advance;
        if (out_h) *out_h = st->size_px * 1.25;
    }
}

void tr_panel_draw_text_box(const tr_gfx_t *g, cairo_t *cr, const char *text,
                            double x, double y, double w, double h,
                            const tr_text_style_t *st, tr_rgba_t color) {
    if (!text || !text[0] || w <= 1.0) return;

    if (g->has_pango) {
        PangoLayout *layout = g->pango_cairo_create_layout(cr);
        PangoFontDescription *desc = g->pango_font_description_new();
        g->pango_font_description_set_family(desc, st->family);
        g->pango_font_description_set_weight(desc, st->weight);
        g->pango_font_description_set_absolute_size(desc, st->size_px * (double)TR_PANGO_SCALE);
        g->pango_layout_set_font_description(layout, desc);
        g->pango_layout_set_single_paragraph_mode(layout, 1);
        g->pango_layout_set_width(layout, (int)(w * (double)TR_PANGO_SCALE));
        g->pango_layout_set_alignment(layout, st->align);
        g->pango_layout_set_ellipsize(layout, st->ellipsize);
        g->pango_layout_set_text(layout, text, -1);

        int pw = 0, ph = 0;
        g->pango_layout_get_pixel_size(layout, &pw, &ph);
        double ty = floor(y + (h - (double)ph) * 0.5 + 0.5);

        g->save(cr);
        tr_panel_set_color(g, cr, color);
        g->move_to(cr, floor(x + 0.5), ty);
        g->pango_cairo_show_layout(cr, layout);
        g->restore(cr);

        g->pango_font_description_free(desc);
        g->g_object_unref(layout);
    } else {
        g->save(cr);
        g->rectangle(cr, x, y, w, h);
        g->clip(cr);
        g->select_font_face(cr, st->family, TR_CAIRO_FONT_SLANT_NORMAL,
                            st->weight >= TR_PANGO_WEIGHT_SEMIBOLD
                                ? TR_CAIRO_FONT_WEIGHT_BOLD
                                : TR_CAIRO_FONT_WEIGHT_NORMAL);
        g->set_font_size(cr, st->size_px);
        cairo_text_extents_t ext;
        g->text_extents(cr, text, &ext);
        double tx = x;
        if (st->align == TR_PANGO_ALIGN_CENTER) {
            tx = x + (w - ext.x_advance) * 0.5;
        } else if (st->align == TR_PANGO_ALIGN_RIGHT) {
            tx = x + w - ext.x_advance;
        }
        double ty = floor(y + (h + st->size_px * 0.72) * 0.5 + 0.5);
        tr_panel_set_color(g, cr, color);
        g->move_to(cr, floor(tx + 0.5), ty);
        g->show_text(cr, text);
        g->restore(cr);
    }
}

/* ============================================================================
 * Signature TailRemote Vector Icons & QR Code Renderer
 * ============================================================================ */

void tr_panel_draw_icon_close(const tr_gfx_t *g, cairo_t *cr,
                              double cx, double cy, tr_rgba_t col) {
    g->save(cr);
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.5);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    double d = 4.5;
    g->move_to(cr, cx - d, cy - d);
    g->line_to(cr, cx + d, cy + d);
    g->move_to(cr, cx + d, cy - d);
    g->line_to(cr, cx - d, cy + d);
    g->stroke(cr);
    g->restore(cr);
}

void tr_panel_draw_icon_network(const tr_gfx_t *g, cairo_t *cr,
                                double cx, double cy, tr_rgba_t col) {
    g->save(cr);
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.45);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    double r = 7.5;
    g->new_sub_path(cr);
    g->arc(cr, cx, cy, r, 0.0, 2.0 * M_PI);
    g->stroke(cr);
    /* Equator + meridian */
    g->move_to(cr, cx - r, cy);
    g->line_to(cr, cx + r, cy);
    g->move_to(cr, cx, cy - r);
    g->line_to(cr, cx, cy + r);
    g->stroke(cr);
    /* Subtle vertical oval meridian */
    g->save(cr);
    g->translate(cr, cx, cy);
    g->scale(cr, 0.48, 1.0);
    g->new_sub_path(cr);
    g->arc(cr, 0.0, 0.0, r, 0.0, 2.0 * M_PI);
    g->stroke(cr);
    g->restore(cr);
    g->restore(cr);
}

void tr_panel_draw_icon_chevron_down(const tr_gfx_t *g, cairo_t *cr,
                                     double cx, double cy, tr_rgba_t col) {
    g->save(cr);
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.4);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    g->set_line_join(cr, TR_CAIRO_LINE_JOIN_ROUND);
    g->move_to(cr, cx - 3.4, cy - 1.5);
    g->line_to(cr, cx, cy + 1.9);
    g->line_to(cr, cx + 3.4, cy - 1.5);
    g->stroke(cr);
    g->restore(cr);
}

void tr_panel_draw_icon_question_circle(const tr_gfx_t *g, cairo_t *cr,
                                        double cx, double cy, tr_rgba_t col) {
    g->save(cr);
    tr_panel_set_color(g, cr, tr_panel_rgba_with_alpha(col, 0.85));
    g->set_line_width(cr, 1.05);
    g->new_sub_path(cr);
    g->arc(cr, cx, cy, 5.2, 0.0, 2.0 * M_PI);
    g->stroke(cr);

    tr_panel_set_color(g, cr, col);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    g->new_sub_path(cr);
    g->arc(cr, cx, cy - 1.4, 1.6, M_PI, M_PI * 0.2);
    g->line_to(cr, cx, cy + 0.6);
    g->stroke(cr);

    g->new_sub_path(cr);
    g->arc(cr, cx, cy + 2.5, 0.7, 0.0, 2.0 * M_PI);
    g->fill(cr);
    g->restore(cr);
}

void tr_panel_draw_checkbox(const tr_gfx_t *g, cairo_t *cr, tr_rect_t r,
                            bool checked, bool hovered, const tr_palette_t *pal) {
    if (checked) {
        tr_rgba_t bg = hovered ? pal->accent_hover : pal->accent;
        tr_panel_fill_stroke_rounded_rect(g, cr, r.x, r.y, r.w, r.h, 4.0, bg, tr_panel_rgba_make(0, 0, 0, 0), 0.0);
        g->save(cr);
        tr_panel_set_color(g, cr, pal->accent_fg);
        g->set_line_width(cr, 1.7);
        g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
        g->set_line_join(cr, TR_CAIRO_LINE_JOIN_ROUND);
        g->move_to(cr, r.x + 3.6, r.y + r.h * 0.52);
        g->line_to(cr, r.x + r.w * 0.43, r.y + r.h - 3.8);
        g->line_to(cr, r.x + r.w - 3.3, r.y + 3.8);
        g->stroke(cr);
        g->restore(cr);
    } else {
        tr_rgba_t bg = hovered ? pal->hover : tr_panel_rgba_with_alpha(pal->fg, 0.04);
        tr_rgba_t bd = hovered ? pal->border_strong : pal->border;
        tr_panel_fill_stroke_rounded_rect(g, cr, r.x, r.y, r.w, r.h, 4.0, bg, bd, 1.0);
    }
}

static void draw_icon_link(const tr_gfx_t *g, cairo_t *cr,
                           double cx, double cy, tr_rgba_t col) {
    g->save(cr);
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.55);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    g->set_line_join(cr, TR_CAIRO_LINE_JOIN_ROUND);

    /* Two interlocking rounded pill halves rotated cleanly */
    g->translate(cr, cx, cy);
    g->move_to(cr, -1.5, 1.5);
    g->line_to(cr, 1.5, -1.5);
    g->stroke(cr);

    /* Bottom-left loop */
    g->move_to(cr, -0.5, 3.0);
    g->line_to(cr, -2.5, 5.0);
    g->arc(cr, -4.0, 3.5, 2.1, M_PI * 0.25, M_PI * 1.25);
    g->line_to(cr, -3.5, 0.0);
    g->stroke(cr);

    /* Top-right loop */
    g->move_to(cr, 0.5, -3.0);
    g->line_to(cr, 2.5, -5.0);
    g->arc(cr, 4.0, -3.5, 2.1, -M_PI * 0.75, M_PI * 0.25);
    g->line_to(cr, 3.5, 0.0);
    g->stroke(cr);
    g->restore(cr);
}

static void draw_icon_check(const tr_gfx_t *g, cairo_t *cr,
                            double cx, double cy, tr_rgba_t col) {
    g->save(cr);
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.8);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    g->set_line_join(cr, TR_CAIRO_LINE_JOIN_ROUND);
    g->move_to(cr, cx - 4.2, cy + 0.2);
    g->line_to(cr, cx - 1.2, cy + 3.2);
    g->line_to(cr, cx + 4.4, cy - 3.0);
    g->stroke(cr);
    g->restore(cr);
}

void tr_panel_draw_icon_refresh(const tr_gfx_t *g, cairo_t *cr,
                                double cx, double cy, tr_rgba_t col) {
    g->save(cr);
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.5);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    g->set_line_join(cr, TR_CAIRO_LINE_JOIN_ROUND);
    double r = 5.0;
    g->arc(cr, cx, cy, r, -M_PI * 0.75, M_PI * 0.80);
    g->stroke(cr);
    /* Arrowhead at top-right */
    double ax = cx + r * cos(-M_PI * 0.75);
    double ay = cy + r * sin(-M_PI * 0.75);
    g->move_to(cr, ax - 0.5, ay + 3.2);
    g->line_to(cr, ax, ay);
    g->line_to(cr, ax + 3.2, ay + 0.5);
    g->stroke(cr);
    g->restore(cr);
}

void tr_panel_draw_icon_device(const tr_gfx_t *g, cairo_t *cr,
                               double cx, double cy, bool is_desktop, tr_rgba_t col) {
    g->save(cr);
    tr_panel_set_color(g, cr, col);
    g->set_line_width(cr, 1.45);
    g->set_line_cap(cr, TR_CAIRO_LINE_CAP_ROUND);
    g->set_line_join(cr, TR_CAIRO_LINE_JOIN_ROUND);
    if (is_desktop) {
        /* Desktop monitor */
        tr_panel_path_rounded_rect(g, cr, cx - 7.5, cy - 6.0, 15.0, 9.5, 1.8);
        g->stroke(cr);
        g->move_to(cr, cx, cy + 3.5);
        g->line_to(cr, cx, cy + 6.2);
        g->move_to(cr, cx - 4.0, cy + 6.2);
        g->line_to(cr, cx + 4.0, cy + 6.2);
        g->stroke(cr);
    } else {
        /* Laptop silhouette */
        tr_panel_path_rounded_rect(g, cr, cx - 6.5, cy - 5.5, 13.0, 8.8, 1.6);
        g->stroke(cr);
        g->move_to(cr, cx - 8.5, cy + 5.2);
        g->line_to(cr, cx + 8.5, cy + 5.2);
        g->stroke(cr);
    }
    g->restore(cr);
}

void tr_panel_draw_signal_bars(const tr_gfx_t *g, cairo_t *cr,
                               double x, double bottom_y,
                               int active_bars, tr_rgba_t active_col, tr_rgba_t inactive_col) {
    const double bw = 2.5;
    const double gap = 1.5;
    for (int i = 0; i < 3; ++i) {
        double bh = 4.0 + (double)i * 2.8;
        double bx = x + (double)i * (bw + gap);
        tr_panel_path_rounded_rect(g, cr, bx, bottom_y - bh, bw, bh, 1.0);
        tr_panel_set_color(g, cr, (i < active_bars) ? active_col : inactive_col);
        g->fill(cr);
    }
}

void tr_panel_draw_toggle_switch(const tr_gfx_t *g, cairo_t *cr,
                                 tr_rect_t r, bool on, bool hovered, const tr_palette_t *pal) {
    tr_rgba_t track = on ? (hovered ? pal->accent_hover : pal->accent)
                         : (hovered ? pal->hover : tr_panel_rgba_with_alpha(pal->fg, 0.16));
    tr_rgba_t border = on ? tr_panel_rgba_make(0, 0, 0, 0) : pal->border;
    tr_panel_fill_stroke_rounded_rect(g, cr, r.x, r.y, r.w, r.h, r.h * 0.5, track, border, on ? 0.0 : 1.0);

    double knob_d = r.h - 4.0;
    double kx = on ? (r.x + r.w - 2.0 - knob_d) : (r.x + 2.0);
    double ky = r.y + 2.0;
    tr_rgba_t knob_col = on ? pal->accent_fg : tr_panel_rgba_make(1.0, 1.0, 1.0, 0.92);
    tr_panel_path_rounded_rect(g, cr, kx, ky, knob_d, knob_d, knob_d * 0.5);
    tr_panel_set_color(g, cr, knob_col);
    g->fill(cr);
}

/* One-corner rounded rect path for TailRemote's architectural QR finder patterns */
static void path_one_corner_rect(const tr_gfx_t *g, cairo_t *cr,
                                 double x, double y, double w, double h,
                                 int corner, double radius) {
    double tl = (corner == 0) ? radius : 0.0;
    double tr = (corner == 1) ? radius : 0.0;
    double bl = (corner == 2) ? radius : 0.0;
    g->new_sub_path(cr);
    if (tr > 0.0) {
        g->arc(cr, x + w - tr, y + tr, tr, -M_PI * 0.5, 0.0);
    } else {
        g->move_to(cr, x + w, y);
    }
    g->line_to(cr, x + w, y + h);
    if (bl > 0.0) {
        g->arc(cr, x + bl, y + h - bl, bl, M_PI * 0.5, M_PI);
    } else {
        g->line_to(cr, x, y + h);
    }
    if (tl > 0.0) {
        g->arc(cr, x + tl, y + tl, tl, M_PI, M_PI * 1.5);
    } else {
        g->line_to(cr, x, y);
    }
    g->close_path(cr);
}

void tr_panel_draw_qr_badge(const tr_gfx_t *g, cairo_t *cr, tr_rect_t badge,
                            const uint8_t qr_buf[MINIQR_BUF_LEN], bool qr_valid,
                            bool hovered, const tr_palette_t *pal) {
    if (!pal->is_light) {
        tr_rgba_t badge_bg = tr_panel_rgba_make(1.0, 1.0, 1.0, 1.0);
        tr_rgba_t badge_border = hovered ? pal->accent : tr_panel_rgba_make(0.0, 0.0, 0.0, 0.0);
        tr_panel_fill_stroke_rounded_rect(g, cr, badge.x, badge.y, badge.w, badge.h, 8.0,
                                          badge_bg, badge_border, hovered ? 1.5 : 0.0);
    } else if (hovered) {
        tr_panel_fill_stroke_rounded_rect(g, cr, badge.x - 2.0, badge.y - 2.0,
                                          badge.w + 4.0, badge.h + 4.0, 8.0,
                                          tr_panel_rgba_make(0.0, 0.0, 0.0, 0.0), pal->accent, 1.5);
    }

    if (!qr_valid) return;
    int n = miniqr_getSize(qr_buf);
    if (n < 21) return;

    double inset = pal->is_light ? 0.0 : 4.0;
    double avail = badge.w - inset * 2.0;
    double m = avail / (double)n;
    double qx = badge.x + inset;
    double qy = badge.y + inset;

    tr_rgba_t ink = tr_panel_rgba_make(0x14 / 255.0, 0x16 / 255.0, 0x1A / 255.0, 1.0);
    g->save(cr);
    /* Clip all four corners at the finder radius */
    tr_panel_path_rounded_rect(g, cr, qx, qy, avail, avail, 2.5 * m);
    g->clip(cr);
    tr_panel_set_color(g, cr, ink);

    /* Non-finder data modules with 0.16px overlap */
    double ov = 0.16;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            bool is_finder = (x < 7 && y < 7) || (x >= n - 7 && y < 7) || (x < 7 && y >= n - 7);
            if (is_finder) continue;
            if (miniqr_getModule(qr_buf, x, y)) {
                g->rectangle(cr, qx + (double)x * m - ov * 0.5,
                             qy + (double)y * m - ov * 0.5,
                             m + ov, m + ov);
            }
        }
    }
    g->fill(cr);

    /* Three 7x7 finder patterns with only the outer-facing corner rounded */
    const int finders[3][3] = {
        { 0, 0, 0 },       /* top-left */
        { n - 7, 0, 1 },   /* top-right */
        { 0, n - 7, 2 },   /* bottom-left */
    };
    g->set_line_join(cr, TR_CAIRO_LINE_JOIN_MITER);
    for (int i = 0; i < 3; ++i) {
        double bx = qx + (double)finders[i][0] * m;
        double by = qy + (double)finders[i][1] * m;
        int corner = finders[i][2];

        g->set_line_width(cr, m);
        path_one_corner_rect(g, cr, bx + 0.5 * m, by + 0.5 * m, 6.0 * m, 6.0 * m, corner, 2.0 * m);
        g->stroke(cr);

        path_one_corner_rect(g, cr, bx + 2.0 * m, by + 2.0 * m, 3.0 * m, 3.0 * m, corner, 1.0 * m);
        g->fill(cr);
    }
    g->restore(cr);
}

void tr_panel_draw_dot_label(const tr_gfx_t *g, cairo_t *cr,
                             double x, double y, double w,
                             tr_rgba_t dot_col, tr_rgba_t text_col,
                             const char *text, const tr_text_style_t *style) {
    tr_panel_draw_circle_dot(g, cr, x + 3.0, y + 9.0, 2.8, dot_col);
    tr_panel_draw_text_box(g, cr, text, x + 11.0, y, w - 11.0, 18.0, style, text_col);
}

void tr_panel_draw_secondary_btn(const tr_gfx_t *g, cairo_t *cr, tr_rect_t r,
                                 const char *label, bool disabled, bool hot, bool pressed,
                                 const tr_text_style_t *style, const tr_palette_t *pal) {
    tr_rgba_t bg = disabled ? pal->surface_alt
                 : pressed  ? pal->btn_secondary_press
                 : hot      ? pal->btn_secondary_hover
                            : pal->btn_secondary;
    tr_rgba_t bd = (hot && !disabled) ? pal->border_strong : pal->btn_secondary_border;
    tr_rgba_t fg = disabled ? pal->fg_secondary : pal->btn_secondary_fg;
    tr_panel_fill_stroke_rounded_rect(g, cr, r.x, r.y, r.w, r.h, 8.0, bg, bd, 1.0);
    tr_panel_draw_text_box(g, cr, label, r.x, r.y, r.w, r.h, style, fg);
}

void tr_panel_draw_share_action_btn(const tr_gfx_t *g, cairo_t *cr, tr_rect_t r,
                                    const tr_text_style_t *f_btn, const tr_palette_t *pal,
                                    bool ready, bool copied, bool has_ai_cli,
                                    bool hot, bool prs) {
    tr_rgba_t bg = copied ? pal->emerald
                 : prs    ? pal->accent_press
                 : hot    ? pal->accent_hover
                          : pal->accent;
    tr_rgba_t fg = copied ? tr_panel_pick_wcag_button_fg(pal->emerald) : pal->accent_fg;
    tr_panel_draw_primary_btn_chrome(g, cr, r, 8.0, bg, pal);
    const char *label = ready ? (copied ? "Copied" : "Copy Link")
                      : (has_ai_cli ? "Fix with AI" : "Copy Prompt for AI");
    if (ready) {
        double tw = 0.0, th = 0.0;
        tr_panel_measure_text(g, cr, label, f_btn, r.w - 30.0, &tw, &th);
        double iw = 13.0, gap = 6.0, sx = r.x + (r.w - (iw + gap + tw)) * 0.5;
        if (copied) draw_icon_check(g, cr, sx + iw * 0.5, r.y + r.h * 0.5, fg);
        else        draw_icon_link(g, cr, sx + iw * 0.5, r.y + r.h * 0.5, fg);
        tr_panel_draw_text_box(g, cr, label, sx + iw + gap, r.y, tw + 4.0, r.h, f_btn, fg);
    } else {
        tr_text_style_t f_ai = *f_btn;
        f_ai.align = TR_PANGO_ALIGN_CENTER;
        tr_panel_draw_text_box(g, cr, label, r.x + 8.0, r.y, r.w - 16.0, r.h, &f_ai, fg);
    }
}
