#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TR_CAPTURE_BACKEND_NONE   = 0,
    TR_CAPTURE_BACKEND_WLR    = 1,
    TR_CAPTURE_BACKEND_PORTAL = 2,
    TR_CAPTURE_BACKEND_X11    = 3,
} tr_capture_backend_t;

typedef struct tr_portal_session tr_portal_session_t;
struct tr_capture_pw;
typedef void (*tr_portal_closed_cb)(void *userdata);

typedef struct tr_portal_vdisp_caps {
    bool virtual_displays;
    bool display_modes;
} tr_portal_vdisp_caps_t;

typedef struct tr_portal_input_ops {
    void (*ref)(void *ctx);
    void (*unref)(void *ctx);
    void (*stream_size)(void *ctx, uint32_t *w, uint32_t *h);
    int (*pointer_motion_abs)(void *ctx, double x, double y);
    int (*pointer_motion)(void *ctx, double dx, double dy);
    int (*pointer_button)(void *ctx, int32_t button_evdev, uint32_t state);
    int (*pointer_axis)(void *ctx, double dx, double dy);
    int (*pointer_axis_discrete)(void *ctx, uint32_t axis, int32_t steps);
    int (*keyboard_keycode)(void *ctx, int32_t keycode_evdev, uint32_t state);
    int (*keyboard_keysym)(void *ctx, int32_t keysym, uint32_t state);
} tr_portal_input_ops_t;

struct tr_portal_session_base {
    const tr_portal_input_ops_t *ops;
};

tr_capture_backend_t tr_capture_select_backend(bool has_wlr_screencopy, bool has_wayland);
tr_capture_backend_t tr_capture_detect_backend(void);

bool tr_portal_token_path(char *out, size_t cap);
bool tr_portal_token_load(char *out, size_t cap);
bool tr_portal_token_save(const char *token);
void tr_portal_token_clear(void);

bool tr_portal_virtual_token_path(char *out, size_t cap);
bool tr_portal_virtual_token_load(char *out, size_t cap);
bool tr_portal_virtual_token_save(const char *token);
void tr_portal_virtual_token_clear(void);

bool tr_portal_parse_version(const char *str, int *major_out, int *minor_out);
tr_portal_vdisp_caps_t tr_portal_eval_vdisp_caps(const char *xdg_current_desktop,
                                                 uint32_t available_source_types,
                                                 int kwin_major,
                                                 int kwin_minor);
tr_portal_vdisp_caps_t tr_portal_detect_vdisp_caps(void);

tr_portal_session_t *tr_portal_session_open(bool show_cursor);
tr_portal_session_t *tr_portal_session_open_virtual(bool show_cursor);
tr_portal_session_t *tr_portal_session_ref(tr_portal_session_t *ps);
void tr_portal_session_unref(tr_portal_session_t *ps);
void tr_portal_session_close(tr_portal_session_t *ps);

int tr_portal_session_dup_pipewire_fd(tr_portal_session_t *ps);
int tr_portal_session_open_pw_fd(tr_portal_session_t *ps);
uint32_t tr_portal_session_stream_node_id(const tr_portal_session_t *ps);
void tr_portal_session_stream_size(const tr_portal_session_t *ps, uint32_t *w, uint32_t *h);
void tr_portal_session_update_stream_size(tr_portal_session_t *ps, uint32_t w, uint32_t h);
void tr_portal_session_set_logical_size(tr_portal_session_t *ps, uint32_t w, uint32_t h);
void tr_portal_session_add_closed_cb(tr_portal_session_t *ps, tr_portal_closed_cb cb, void *userdata);
void tr_portal_session_remove_closed_cb(tr_portal_session_t *ps, tr_portal_closed_cb cb, void *userdata);
bool tr_portal_session_is_open(const tr_portal_session_t *ps);
bool tr_portal_session_is_virtual(const tr_portal_session_t *ps);
const tr_portal_input_ops_t *tr_portal_session_input_ops(const tr_portal_session_t *ps);

bool tr_portal_virtual_matches_output(const char *id);
bool tr_portal_virtual_is_id(const char *id);
int tr_portal_virtual_ensure(int width, int height, int fps, float scale,
                             char *out_name, size_t out_cap, bool *out_created);
int tr_portal_virtual_remove(const char *id);
bool tr_portal_virtual_get_display(int32_t *w_out, int32_t *h_out,
                                   int32_t *fps_out, float *scale_out);
tr_portal_session_t *tr_portal_virtual_acquire(uint32_t *req_w_out, uint32_t *req_h_out);
void tr_portal_virtual_update_actual_size(tr_portal_session_t *session, uint32_t w, uint32_t h);
void tr_portal_virtual_attach_pw(struct tr_capture_pw *pw, tr_portal_session_t *session);
void tr_portal_virtual_detach_pw(struct tr_capture_pw *pw);

#ifdef __cplusplus
}
#endif
