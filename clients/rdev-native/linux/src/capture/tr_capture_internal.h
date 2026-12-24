#pragma once

#include "tr_capture.h"
#include "tr_capture_pipewire.h"
#include "tr_portal_session.h"

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/types.h>

#define TR_MAX_OUTPUTS 16
#define TR_BUF_SLOTS 3

struct gbm_device;
struct gbm_bo;

typedef struct gbm_device *(*pfn_gbm_create_device)(int fd);
typedef void (*pfn_gbm_device_destroy)(struct gbm_device *gbm);
typedef struct gbm_bo *(*pfn_gbm_bo_create)(struct gbm_device *gbm, uint32_t width,
                                            uint32_t height, uint32_t format, uint32_t flags);
typedef struct gbm_bo *(*pfn_gbm_bo_create_with_modifiers)(struct gbm_device *gbm, uint32_t width,
                                                           uint32_t height, uint32_t format,
                                                           const uint64_t *modifiers,
                                                           unsigned int count);
typedef void (*pfn_gbm_bo_destroy)(struct gbm_bo *bo);
typedef int (*pfn_gbm_bo_get_fd)(struct gbm_bo *bo);
typedef uint32_t (*pfn_gbm_bo_get_stride)(struct gbm_bo *bo);
typedef uint32_t (*pfn_gbm_bo_get_offset)(struct gbm_bo *bo, int plane);
typedef uint64_t (*pfn_gbm_bo_get_modifier)(struct gbm_bo *bo);

typedef struct {
    void                              *so;
    pfn_gbm_create_device              create_device;
    pfn_gbm_device_destroy             device_destroy;
    pfn_gbm_bo_create                  bo_create;
    pfn_gbm_bo_create_with_modifiers   bo_create_with_modifiers;
    pfn_gbm_bo_destroy                 bo_destroy;
    pfn_gbm_bo_get_fd                  bo_get_fd;
    pfn_gbm_bo_get_stride              bo_get_stride;
    pfn_gbm_bo_get_offset              bo_get_offset;
    pfn_gbm_bo_get_modifier            bo_get_modifier;
} gbm_libs_t;

typedef struct {
    struct tr_capture     *cap;
    struct wl_output      *output;
    struct zxdg_output_v1 *xdg_output;
    uint32_t               global_name;
    uint32_t               version;
    char                   name[64];
    int                    refresh_hz;
} wl_output_entry_t;

typedef struct {
    int               fd;
    uint8_t          *data;
    size_t            size;
    uint32_t          width;
    uint32_t          height;
    uint32_t          stride;
    uint32_t          wl_format;
    uint32_t          drm_format;
    struct wl_buffer *wl_buf;
} shm_buf_t;

typedef struct {
    struct gbm_bo    *bo;
    int               fd;
    uint32_t          width;
    uint32_t          height;
    uint32_t          stride;
    uint32_t          offset;
    uint32_t          drm_format;
    uint64_t          modifier;
    uint64_t          id;
    struct wl_buffer *wl_buf;
} dmabuf_buf_t;

typedef struct {
    uint32_t format;
    uint64_t modifier;
} tr_dmabuf_format_pair_t;

struct tr_capture {
    char         display_id[64];
    atomic_int   target_fps;
    tr_frame_cb  on_frame;
    void        *userdata;

    pthread_t    thread;
    bool         started;
    atomic_bool  active;
    atomic_bool  is_headless;
    bool         cursor_hidden_acquired;
    atomic_bool  stop_req;
    atomic_bool  settle_req;
    atomic_bool  show_cursor;
    atomic_bool  cursor_dirty;
    atomic_bool  dmabuf_disabled;
    int          wake_fd;

    /* Wayland objects (capture thread only) */
    struct wl_display                  *dpy;
    struct wl_registry                 *registry;
    struct wl_compositor               *compositor;
    struct zxdg_output_manager_v1      *xdg_output_mgr;
    struct zwp_idle_inhibit_manager_v1 *idle_inhibit_mgr;
    struct wl_surface                  *idle_surface;
    struct zwp_idle_inhibitor_v1       *idle_inhibitor;
    struct wl_shm                      *shm;
    struct zwp_linux_dmabuf_v1         *linux_dmabuf;
    uint32_t                            dmabuf_ver;
    struct zwlr_screencopy_manager_v1  *screencopy_mgr;
    uint32_t                            screencopy_ver;

    gbm_libs_t               gbm;
    int                      drm_fd;
    struct gbm_device       *gbm_dev;
    bool                     has_dmabuf_main_device;
    dev_t                    dmabuf_main_device;
    int                      preferred_render_idx;
    atomic_int               selected_render_idx;
    void                    *dmabuf_format_table;
    size_t                   dmabuf_format_table_size;
    tr_dmabuf_format_pair_t *dmabuf_formats;
    size_t                   dmabuf_format_count;
    size_t                   dmabuf_format_cap;

    wl_output_entry_t outputs[TR_MAX_OUTPUTS];
    int               output_count;
    struct wl_output *target_output;
    char              target_output_name[64];
    bool              wayland_initialized;
    int               monitor_hz;

    shm_buf_t    bufs[TR_BUF_SLOTS];
    dmabuf_buf_t dmabufs[TR_BUF_SLOTS];
    uint8_t     *flip_bufs[TR_BUF_SLOTS];
    size_t       flip_caps[TR_BUF_SLOTS];
    int          capture_idx;
    bool         active_is_dmabuf;

    pthread_t       worker_thread;
    bool            worker_started;
    pthread_mutex_t mb_mu;
    pthread_cond_t  mb_cv;
    bool            mb_stop;
    bool            mb_has_frame;
    bool            mb_has_new;
    bool            mb_is_settle;
    bool            mb_is_dmabuf;
    bool            mb_was_flipped;
    int             mb_idx;
    int             worker_idx;
    int64_t         mb_pts_us;

    struct zwlr_screencopy_frame_v1 *active_frame;
    bool     use_damage_next;
    bool     got_shm_info;
    uint32_t shm_fmt;
    uint32_t shm_w;
    uint32_t shm_h;
    uint32_t shm_stride;
    bool     got_dmabuf_info;
    uint32_t dmabuf_fmt;
    uint32_t dmabuf_w;
    uint32_t dmabuf_h;
    uint32_t frame_flags;
    bool     frame_done;
    bool     frame_failed;

    bool                 use_portal;
    bool                 portal_is_virtual;
    tr_portal_session_t *portal_session;
    tr_capture_pw_t     *pw_cap;
};

bool tr_capture_has_sway_sock(void);
bool tr_capture_sway_is_owned_headless(const char *display_id);
int  tr_capture_parse_sway_outputs_json(const char *json, size_t json_len,
                                        const char *owned_headless,
                                        tr_display_t *out, int max_out);
int  tr_capture_sway_list_displays(tr_display_t *out, int max_out);
int  tr_capture_sway_ensure_headless(int width, int height, int fps, float scale,
                                     char *out_name, size_t out_cap, bool *out_created);
int  tr_capture_sway_remove_headless(const char *name);
void tr_capture_sway_wake_dpms(void);

static inline bool is_headless_display_id(const char *display_id) {
    if (!display_id || !display_id[0]) {
        return false;
    }
    return strcmp(display_id, "TAILREMOTE") == 0 ||
           tr_capture_sway_is_owned_headless(display_id);
}

void tr_capture_wake_dpms(void);
void tr_capture_sync_cursor_hide(tr_capture_t *cap);
void tr_capture_release_cursor_hide(tr_capture_t *cap);

bool tr_capture_open_wayland(tr_capture_t *cap);
void tr_capture_close_wayland(tr_capture_t *cap);
void tr_capture_start_frame(tr_capture_t *cap);
void tr_capture_release_dmabufs(tr_capture_t *cap);

bool tr_capture_is_supported_dmabuf_format(uint32_t fmt);
bool tr_capture_resolve_render_node_from_dev(dev_t dev, int *out_render_idx);
void tr_capture_dmabuf_set_format_table(tr_capture_t *cap, int32_t fd, uint32_t size);
void tr_capture_dmabuf_add_tranche_formats(tr_capture_t *cap, const uint16_t *indices, size_t count);
void tr_capture_dmabuf_clear_format_table(tr_capture_t *cap);
void tr_capture_dmabuf_clear_formats(tr_capture_t *cap);
bool tr_capture_dmabuf_format_supported(const tr_capture_t *cap, uint32_t drm_fmt, uint64_t mod);
bool tr_capture_gbm_init(tr_capture_t *cap);
void tr_capture_gbm_destroy(tr_capture_t *cap);
int  tr_capture_dmabuf_ensure(tr_capture_t *cap, dmabuf_buf_t *b,
                              uint32_t w, uint32_t h, uint32_t drm_fmt);
