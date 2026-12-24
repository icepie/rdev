#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bitmask matching web/input.js binary/JSON modifier flags */
enum {
    TR_MOD_SHIFT = 1 << 0,
    TR_MOD_CTRL  = 1 << 1,
    TR_MOD_ALT   = 1 << 2,
    TR_MOD_META  = 1 << 3,
};

typedef enum {
    TR_DROP_KIND_DEFAULT = 0,
    TR_DROP_KIND_FOLDER  = 1,
    TR_DROP_KIND_APP     = 2,
} tr_drop_kind_t;

typedef struct {
    tr_drop_kind_t kind;
    char label[128];
    char path[512];     /* non-empty when kind == TR_DROP_KIND_FOLDER */
    char app_name[128];
    bool track_window;
    char window_id[64];
    int rel_x;
    int rel_y;
    int win_w;
    int win_h;
} tr_drop_target_t;

typedef struct tr_input tr_input_t;
struct tr_portal_session;

tr_input_t *tr_input_create(void);
tr_input_t *tr_input_create_for_display(const char *display_id);
void tr_input_set_output(tr_input_t *in, const char *display_id);
void tr_input_set_portal_session(tr_input_t *in, struct tr_portal_session *portal);
void tr_input_destroy(tr_input_t *in);

typedef enum {
    TR_MAGNIFY_BEGIN  = 0,
    TR_MAGNIFY_CHANGE = 1,
    TR_MAGNIFY_END    = 2,
} tr_magnify_phase_t;

/* Mouse & keyboard injection over Wayland virtual pointer/keyboard protocols (zero-root). */
void tr_input_mouse_move(tr_input_t *in, double norm_x, double norm_y);
void tr_input_mouse_button(tr_input_t *in, uint32_t button_index, bool down);
void tr_input_mouse_wheel(tr_input_t *in, double dx, double dy);
void tr_input_magnify(tr_input_t *in, tr_magnify_phase_t phase,
                      bool has_pos, double norm_x, double norm_y, double amount);
void tr_input_key(tr_input_t *in, const char *dom_code, bool down, uint8_t mods);
void tr_input_text(tr_input_t *in, const char *utf8_text);
void tr_input_release_all(tr_input_t *in);

/* Keep Hyprland / hypridle awake while a viewer session is active. */
void tr_input_set_idle_inhibit(tr_input_t *in, bool active);

/* Rich clipboard via ext-data-control-v1 / zwlr-data-control-v1.
 * On success, *data_out is heap-allocated and NUL-terminated at (*data_out)[*len_out]; caller frees *data_out. */
int tr_clipboard_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out);
int tr_clipboard_write(const char *mime, const uint8_t *data, size_t len);

/* Dynamic drag-drop target probe (Phase 2) via hyprctl clients + /proc/<pid>/cwd. */
int tr_drop_target_probe(double norm_x, double norm_y, const char *display_id,
                         tr_drop_target_t *out);
int tr_drop_target_resolve_tracked_window(const char *window_id,
                                          int rel_x, int rel_y,
                                          int orig_w, int orig_h,
                                          double *out_nx, double *out_ny,
                                          char *out_display, size_t out_display_cap);

#ifdef __cplusplus
}
#endif
