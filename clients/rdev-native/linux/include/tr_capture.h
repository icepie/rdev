#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char id[64];
    char name[128];
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    int32_t refresh_hz;
    float scale;
    bool primary;
    bool headless;
} tr_display_t;

#define TR_FRAME_MAX_PLANES 4

#define TR_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define TR_DRM_FORMAT_ARGB8888 TR_FOURCC('A', 'R', '2', '4')
#define TR_DRM_FORMAT_XRGB8888 TR_FOURCC('X', 'R', '2', '4')
#define TR_DRM_FORMAT_ABGR8888 TR_FOURCC('A', 'B', '2', '4')
#define TR_DRM_FORMAT_XBGR8888 TR_FOURCC('X', 'B', '2', '4')
#define TR_DRM_FORMAT_BGRA8888 TR_FOURCC('B', 'A', '2', '4')
#define TR_DRM_FORMAT_BGRX8888 TR_FOURCC('B', 'X', '2', '4')
#define TR_DRM_FORMAT_RGBA8888 TR_FOURCC('R', 'A', '2', '4')
#define TR_DRM_FORMAT_RGBX8888 TR_FOURCC('R', 'X', '2', '4')
#define TR_DRM_FORMAT_NV12     TR_FOURCC('N', 'V', '1', '2')

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t drm_format;
    uint64_t drm_modifier;
    uint64_t dmabuf_id;
    int dmabuf_fd;          /* >= 0 if is_dmabuf == true, owned by caller during callback */
    uint32_t dmabuf_num_planes;
    int dmabuf_plane_fds[TR_FRAME_MAX_PLANES];
    uint32_t dmabuf_plane_offsets[TR_FRAME_MAX_PLANES];
    uint32_t dmabuf_plane_strides[TR_FRAME_MAX_PLANES];
    const uint8_t *shm_data;/* non-NULL if is_dmabuf == false (XRGB8888 / ARGB8888) */
    size_t shm_size;
    int64_t pts_us;         /* monotonic microseconds */
    bool is_dmabuf;
    bool is_settle;         /* true for post-stop static refinement frames */
    bool y_invert;
} tr_frame_t;

typedef void (*tr_frame_cb)(const tr_frame_t *frame, void *userdata);

typedef struct tr_capture tr_capture_t;
struct tr_portal_session;

/* Return true when the active compositor supports headless virtual displays. */
bool tr_capture_supports_virtual_display(void);

/* Enumerate Hyprland / Sway / Wayland outputs. Returns count written (<= max_out), or < 0 on error. */
int tr_capture_list_displays(tr_display_t *out, int max_out);

/* Create or resize a headless compositor output (Hyprland "TAILREMOTE" or Sway "HEADLESS-*").
 * Returns 0 on success. If out_created is non-NULL, sets *out_created when newly created. */
int tr_capture_ensure_headless(int width, int height, int fps, float scale,
                               char *out_name, size_t out_cap, bool *out_created);

/* Remove a previously created headless compositor output. Returns 0 on success. */
int tr_capture_remove_headless(const char *name);

/* Create a Wayland capture session targeting display_id (NULL/"" = primary or first output). */
tr_capture_t *tr_capture_create(const char *display_id, int target_fps,
                                tr_frame_cb on_frame, void *userdata);

int tr_capture_start(tr_capture_t *cap);
void tr_capture_stop(tr_capture_t *cap);
void tr_capture_set_show_cursor(tr_capture_t *cap, bool show);
void tr_capture_set_fps(tr_capture_t *cap, int fps);
void tr_capture_disable_dmabuf(tr_capture_t *cap);
void tr_capture_request_settle(tr_capture_t *cap);
int tr_capture_get_drm_render_idx(const tr_capture_t *cap);
struct tr_portal_session *tr_capture_get_portal_session(tr_capture_t *cap);
void tr_capture_destroy(tr_capture_t *cap);

#ifdef __cplusplus
}
#endif
