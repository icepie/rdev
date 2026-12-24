#pragma once

#include "tr_omarchy.h"
#include "tr_panel_state.h"
#include "tr_panel_theme.h"

struct wl_shm;

typedef struct _cairo cairo_t;
typedef struct _cairo_surface cairo_surface_t;
typedef struct _cairo_pattern cairo_pattern_t;
typedef struct _PangoLayout PangoLayout;
typedef struct _PangoFontDescription PangoFontDescription;

typedef struct {
    double x_bearing;
    double y_bearing;
    double width;
    double height;
    double x_advance;
    double y_advance;
} cairo_text_extents_t;

enum {
    TR_CAIRO_FORMAT_ARGB32 = 0,
    TR_CAIRO_STATUS_SUCCESS = 0,
    TR_CAIRO_LINE_CAP_ROUND = 1,
    TR_CAIRO_LINE_JOIN_MITER = 0,
    TR_CAIRO_LINE_JOIN_ROUND = 1,
    TR_CAIRO_ANTIALIAS_DEFAULT = 0,
    TR_CAIRO_ANTIALIAS_NONE = 1,
    TR_CAIRO_FONT_SLANT_NORMAL = 0,
    TR_CAIRO_FONT_WEIGHT_NORMAL = 0,
    TR_CAIRO_FONT_WEIGHT_BOLD = 1,
    TR_PANGO_SCALE = 1024,
    TR_PANGO_WEIGHT_NORMAL = 400,
    TR_PANGO_WEIGHT_MEDIUM = 500,
    TR_PANGO_WEIGHT_SEMIBOLD = 600,
    TR_PANGO_WEIGHT_BOLD = 700,
    TR_PANGO_ELLIPSIZE_NONE = 0,
    TR_PANGO_ELLIPSIZE_START = 1,
    TR_PANGO_ELLIPSIZE_MIDDLE = 2,
    TR_PANGO_ELLIPSIZE_END = 3,
    TR_PANGO_ALIGN_LEFT = 0,
    TR_PANGO_ALIGN_CENTER = 1,
    TR_PANGO_ALIGN_RIGHT = 2,
    TR_PANGO_WRAP_WORD_CHAR = 2,
};

struct wl_cursor_theme;
struct wl_cursor_image {
    uint32_t width;
    uint32_t height;
    uint32_t hotspot_x;
    uint32_t hotspot_y;
    uint32_t delay;
};
struct wl_cursor {
    unsigned int image_count;
    struct wl_cursor_image **images;
    char *name;
};

typedef struct {
    void *h_cairo;
    void *h_pango;
    void *h_pangocairo;
    void *h_gobject;
    void *h_wlcursor;
    bool has_pango;
    bool has_wlcursor;

    /* Cairo */
    cairo_surface_t *(*image_surface_create)(int format, int width, int height);
    cairo_surface_t *(*image_surface_create_for_data)(unsigned char *data, int format,
                                                      int width, int height, int stride);
    void (*surface_destroy)(cairo_surface_t *s);
    void (*surface_flush)(cairo_surface_t *s);
    int (*surface_write_to_png)(cairo_surface_t *s, const char *filename);
    cairo_t *(*create)(cairo_surface_t *target);
    void (*destroy)(cairo_t *cr);
    void (*save)(cairo_t *cr);
    void (*restore)(cairo_t *cr);
    void (*scale)(cairo_t *cr, double sx, double sy);
    void (*translate)(cairo_t *cr, double tx, double ty);
    void (*set_source_rgba)(cairo_t *cr, double r, double g, double b, double a);
    void (*set_source_rgb)(cairo_t *cr, double r, double g, double b);
    cairo_pattern_t *(*pattern_create_linear)(double x0, double y0, double x1, double y1);
    void (*pattern_add_color_stop_rgba)(cairo_pattern_t *pat, double offset, double r, double g, double b, double a);
    void (*set_source)(cairo_t *cr, cairo_pattern_t *source);
    void (*pattern_destroy)(cairo_pattern_t *pat);
    void (*set_line_width)(cairo_t *cr, double width);
    void (*set_line_cap)(cairo_t *cr, int cap);
    void (*set_line_join)(cairo_t *cr, int join);
    void (*set_antialias)(cairo_t *cr, int antialias);
    void (*new_path)(cairo_t *cr);
    void (*new_sub_path)(cairo_t *cr);
    void (*close_path)(cairo_t *cr);
    void (*move_to)(cairo_t *cr, double x, double y);
    void (*line_to)(cairo_t *cr, double x, double y);
    void (*arc)(cairo_t *cr, double xc, double yc, double radius, double a1, double a2);
    void (*rectangle)(cairo_t *cr, double x, double y, double w, double h);
    void (*fill)(cairo_t *cr);
    void (*fill_preserve)(cairo_t *cr);
    void (*stroke)(cairo_t *cr);
    void (*clip)(cairo_t *cr);
    void (*paint)(cairo_t *cr);
    void (*select_font_face)(cairo_t *cr, const char *family, int slant, int weight);
    void (*set_font_size)(cairo_t *cr, double size);
    void (*show_text)(cairo_t *cr, const char *utf8);
    void (*text_extents)(cairo_t *cr, const char *utf8, cairo_text_extents_t *ext);

    /* Optional Pango + PangoCairo + GObject entry points */
    PangoLayout *(*pango_cairo_create_layout)(cairo_t *cr);
    void (*pango_cairo_show_layout)(cairo_t *cr, PangoLayout *layout);
    PangoFontDescription *(*pango_font_description_new)(void);
    void (*pango_font_description_free)(PangoFontDescription *desc);
    void (*pango_font_description_set_family)(PangoFontDescription *desc, const char *family);
    void (*pango_font_description_set_weight)(PangoFontDescription *desc, int weight);
    void (*pango_font_description_set_absolute_size)(PangoFontDescription *desc, double size);
    void (*pango_layout_set_font_description)(PangoLayout *layout, const PangoFontDescription *desc);
    void (*pango_layout_set_text)(PangoLayout *layout, const char *text, int length);
    void (*pango_layout_set_width)(PangoLayout *layout, int width);
    void (*pango_layout_set_wrap)(PangoLayout *layout, int wrap);
    void (*pango_layout_set_ellipsize)(PangoLayout *layout, int ellipsize);
    void (*pango_layout_set_alignment)(PangoLayout *layout, int alignment);
    void (*pango_layout_set_single_paragraph_mode)(PangoLayout *layout, int setting);
    void (*pango_layout_get_pixel_size)(PangoLayout *layout, int *width, int *height);
    void (*g_object_unref)(void *obj);

    /* libwayland-cursor (optional) */
    struct wl_cursor_theme *(*wl_cursor_theme_load)(const char *name, int size, struct wl_shm *shm);
    void (*wl_cursor_theme_destroy)(struct wl_cursor_theme *theme);
    struct wl_cursor *(*wl_cursor_theme_get_cursor)(struct wl_cursor_theme *theme, const char *name);
    struct wl_buffer *(*wl_cursor_image_get_buffer)(struct wl_cursor_image *image);
} tr_gfx_t;

typedef struct {
    double r;
    double g;
    double b;
    double a;
} tr_rgba_t;

typedef struct {
    bool is_light;
    bool omarchy_detected;
    char theme_name[64];

    tr_rgba_t bg;
    tr_rgba_t fg;
    tr_rgba_t fg_secondary;
    tr_rgba_t fg_muted;
    tr_rgba_t surface;
    tr_rgba_t surface_alt;
    tr_rgba_t seg_track;
    tr_rgba_t seg_active;
    tr_rgba_t hover;
    tr_rgba_t press;
    tr_rgba_t border;
    tr_rgba_t border_strong;
    tr_rgba_t divider;
    tr_rgba_t accent;
    tr_rgba_t accent_hover;
    tr_rgba_t accent_press;
    tr_rgba_t accent_fg;
    tr_rgba_t accent_bg;
    tr_rgba_t accent_icon;
    tr_rgba_t btn_secondary;
    tr_rgba_t btn_secondary_hover;
    tr_rgba_t btn_secondary_press;
    tr_rgba_t btn_secondary_border;
    tr_rgba_t btn_secondary_fg;
    tr_rgba_t emerald;
    tr_rgba_t emerald_bg;
    tr_rgba_t emerald_border;
    tr_rgba_t emerald_fg;
    tr_rgba_t warning;
    tr_rgba_t warning_bg;
    tr_rgba_t warning_border;
    tr_rgba_t destructive;
    tr_rgba_t shadow;
} tr_palette_t;

enum {
    TR_PANEL_DEFAULT_W = 460,
    TR_PANEL_MIN_W     = 380,
    TR_PANEL_MAX_W     = 560,
    TR_PANEL_DEFAULT_H = 532,
    TR_PANEL_MIN_H     = 448,
    TR_PANEL_MAX_H     = 680,
    TR_SHADOW_PAD      = 34,
    TR_OUTER_MARGIN    = 18,
    TR_CARD_RADIUS     = 14,
    TR_CARD_PAD        = 16,
    TR_QR_SIZE         = 88,
    TR_HEADER_H        = 46,
    TR_FOOTER_H        = 42,
    TR_PEERS_PAD_Y     = 4,
    TR_PEER_ROW_H      = 56,
    TR_PEER_ACTION_W   = TR_QR_SIZE,
    TR_PEER_ACTION_H   = 28,
};

typedef struct {
    double x;
    double y;
    double w;
    double h;
} tr_rect_t;

typedef enum {
    TR_HIT_NONE = 0,
    TR_HIT_HEADER_DRAG,
    TR_HIT_TAB_TAILSCALE,
    TR_HIT_TAB_DIRECT,
    TR_HIT_CLOSE_BTN,
    TR_HIT_COPY_BTN,
    TR_HIT_AI_FIX,
    TR_HIT_QR_BADGE,
    TR_HIT_DIRECT_TOGGLE,
    TR_HIT_DIRECT_PORT,
    TR_HIT_DIRECT_ADDR,
    TR_HIT_DIRECT_COPY,
    TR_HIT_DIRECT_ROTATE,
    TR_HIT_DIRECT_QR,
    TR_HIT_FOOTER_VERSION,
    TR_HIT_FOOTER_UPDATE,
    TR_HIT_LAUNCH_LOGIN,
    TR_HIT_PEER_ACTION, /* peer_index >= 0 */
    TR_HIT_PEER_NAME,   /* peer_index >= 0 */
    TR_HIT_PEER_ROW,    /* peer_index >= 0 */
    TR_HIT_UPDATE_SHEET_BACKDROP,
    TR_HIT_UPDATE_SHEET_CARD,
    TR_HIT_UPDATE_SHEET_NOW,
    TR_HIT_UPDATE_SHEET_LATER,
} tr_hit_kind_t;

typedef struct {
    tr_hit_kind_t kind;
    int peer_index;
} tr_hit_t;

typedef struct {
    int width;
    int height;
    double content_x;
    double content_y;
    double content_w;
    double content_h;
    tr_rect_t header;
    tr_rect_t seg_track;
    tr_rect_t tab_tailscale;
    tr_rect_t tab_direct;
    tr_rect_t close_btn;

    double share_title_y;
    tr_rect_t share_card;
    /* Tailscale tab controls */
    tr_rect_t qr_badge;
    tr_rect_t copy_btn;
    /* Direct Network (LAN / VPN) tab controls */
    tr_rect_t direct_toggle;
    tr_rect_t direct_port_pill;
    tr_rect_t direct_addr;
    tr_rect_t direct_copy;
    tr_rect_t direct_rotate;
    tr_rect_t direct_qr;

    double peers_title_y;
    tr_rect_t peers_card;

    tr_rect_t footer;
    tr_rect_t footer_version;
    tr_rect_t launch_login_hit;
    tr_rect_t launch_login_box;

    tr_rect_t update_sheet_card;
    tr_rect_t update_sheet_now_btn;
    tr_rect_t update_sheet_later_btn;
} tr_layout_t;

typedef struct {
    const char *family;
    double size_px;
    int weight;    /* TR_PANGO_WEIGHT_* */
    int align;     /* TR_PANGO_ALIGN_* */
    int ellipsize; /* TR_PANGO_ELLIPSIZE_* */
} tr_text_style_t;

tr_rgba_t tr_panel_rgba_make(double r, double g, double b, double a);
tr_rgba_t tr_panel_rgba_with_alpha(tr_rgba_t c, double a);
tr_rgba_t tr_panel_pick_wcag_button_fg(tr_rgba_t button_bg);
void tr_panel_build_palette(const tr_omarchy_theme_t *theme, tr_palette_t *p);
int tr_panel_compute_shadow_pad(bool compositor_sized, bool server_decorations, bool is_omarchy_hypr);
void tr_panel_preferred_size(const tr_panel_state_t *st, int *out_w, int *out_h);
void tr_panel_compute_layout(int w, int h, const tr_panel_state_t *st, tr_layout_t *l);
tr_rect_t tr_panel_peer_row_rect(const tr_layout_t *l, size_t idx, double scroll_y);
tr_rect_t tr_panel_peer_action_btn_rect(const tr_rect_t *row);
tr_rect_t tr_panel_peer_name_hit_rect(const tr_rect_t *row, const tr_rect_t *btn);
double tr_panel_max_peers_scroll(const tr_layout_t *l, size_t peer_count);
tr_hit_t tr_panel_hit_test(const tr_layout_t *l, const tr_panel_state_t *st,
                           double scroll_y, double x, double y);

void tr_panel_set_color(const tr_gfx_t *g, cairo_t *cr, tr_rgba_t c);
void tr_panel_path_rounded_rect(const tr_gfx_t *g, cairo_t *cr,
                                double x, double y, double w, double h, double r);
void tr_panel_fill_stroke_rounded_rect(const tr_gfx_t *g, cairo_t *cr,
                                       double x, double y, double w, double h, double r,
                                       tr_rgba_t fill, tr_rgba_t stroke, double stroke_w);
void tr_panel_draw_card(const tr_gfx_t *g, cairo_t *cr, tr_rect_t r, const tr_palette_t *pal);
void tr_panel_draw_hline(const tr_gfx_t *g, cairo_t *cr,
                         double x1, double x2, double y, tr_rgba_t col);
void tr_panel_draw_circle_dot(const tr_gfx_t *g, cairo_t *cr,
                              double cx, double cy, double r, tr_rgba_t col);
void tr_panel_measure_text(const tr_gfx_t *g, cairo_t *cr, const char *text,
                           const tr_text_style_t *st, double max_w,
                           double *out_w, double *out_h);
void tr_panel_draw_text_box(const tr_gfx_t *g, cairo_t *cr, const char *text,
                            double x, double y, double w, double h,
                            const tr_text_style_t *st, tr_rgba_t color);
void tr_panel_draw_icon_close(const tr_gfx_t *g, cairo_t *cr,
                              double cx, double cy, tr_rgba_t col);
void tr_panel_draw_icon_network(const tr_gfx_t *g, cairo_t *cr,
                                double cx, double cy, tr_rgba_t col);
void tr_panel_draw_icon_chevron_down(const tr_gfx_t *g, cairo_t *cr,
                                     double cx, double cy, tr_rgba_t col);
void tr_panel_draw_icon_question_circle(const tr_gfx_t *g, cairo_t *cr,
                                        double cx, double cy, tr_rgba_t col);
void tr_panel_draw_checkbox(const tr_gfx_t *g, cairo_t *cr, tr_rect_t r,
                            bool checked, bool hovered, const tr_palette_t *pal);
void tr_panel_draw_icon_refresh(const tr_gfx_t *g, cairo_t *cr,
                                double cx, double cy, tr_rgba_t col);
void tr_panel_draw_icon_device(const tr_gfx_t *g, cairo_t *cr,
                               double cx, double cy, bool is_desktop, tr_rgba_t col);
void tr_panel_draw_signal_bars(const tr_gfx_t *g, cairo_t *cr,
                               double x, double bottom_y,
                               int active_bars, tr_rgba_t active_col, tr_rgba_t inactive_col);
void tr_panel_draw_toggle_switch(const tr_gfx_t *g, cairo_t *cr,
                                 tr_rect_t r, bool on, bool hovered, const tr_palette_t *pal);
void tr_panel_draw_qr_badge(const tr_gfx_t *g, cairo_t *cr, tr_rect_t badge,
                            const uint8_t qr_buf[MINIQR_BUF_LEN], bool qr_valid,
                            bool hovered, const tr_palette_t *pal);
void tr_panel_draw_dot_label(const tr_gfx_t *g, cairo_t *cr,
                             double x, double y, double w,
                             tr_rgba_t dot_col, tr_rgba_t text_col,
                             const char *text, const tr_text_style_t *style);
void tr_panel_draw_secondary_btn(const tr_gfx_t *g, cairo_t *cr, tr_rect_t r,
                                 const char *label, bool disabled, bool hot, bool pressed,
                                 const tr_text_style_t *style, const tr_palette_t *pal);
void tr_panel_draw_share_action_btn(const tr_gfx_t *g, cairo_t *cr, tr_rect_t r,
                                    const tr_text_style_t *f_btn, const tr_palette_t *pal,
                                    bool ready, bool copied, bool has_ai_cli,
                                    bool hot, bool prs);
void tr_panel_draw_window_shadow(const tr_gfx_t *g, cairo_t *cr,
                                 double x, double y, double w, double h,
                                 double radius, const tr_palette_t *pal);
void tr_panel_fill_vgrad_rounded_rect(const tr_gfx_t *g, cairo_t *cr,
                                      double x, double y, double w, double h, double r,
                                      tr_rgba_t top, tr_rgba_t bot,
                                      tr_rgba_t stroke, double stroke_w);
void tr_panel_draw_top_specular(const tr_gfx_t *g, cairo_t *cr,
                                double x, double y, double w, double h,
                                double r, tr_rgba_t col);
void tr_panel_draw_primary_btn_chrome(const tr_gfx_t *g, cairo_t *cr,
                                      tr_rect_t r, double radius,
                                      tr_rgba_t base_bg, const tr_palette_t *pal);
void tr_panel_draw_seg_control_bg(const tr_gfx_t *g, cairo_t *cr,
                                  tr_rect_t track, const tr_palette_t *pal);
void tr_panel_draw_seg_active_pill(const tr_gfx_t *g, cairo_t *cr,
                                   tr_rect_t pill, const tr_palette_t *pal);
void tr_panel_draw_icon_update_arrow(const tr_gfx_t *g, cairo_t *cr,
                                     double cx, double cy, double r,
                                     tr_rgba_t circle_col, tr_rgba_t arrow_col);
void tr_panel_draw_update_sheet(const tr_gfx_t *g, cairo_t *cr,
                                const tr_layout_t *l, const tr_palette_t *pal,
                                const tr_panel_state_t *st,
                                tr_hit_t hovered, tr_hit_t pressed);

void tr_panel_render(const tr_gfx_t *g, cairo_t *cr, double scale_x, double scale_y,
                     tr_layout_t *l, const tr_palette_t *pal,
                     const tr_panel_state_t *st, double scroll_y,
                     tr_hit_t hovered, tr_hit_t pressed, int64_t now_ms);
