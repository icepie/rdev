#pragma once

#include "tr_panel_view.h"

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>

typedef struct {
    struct wl_buffer *buffer;
    uint8_t *data;
    size_t size;
    int phys_w;
    int phys_h;
    bool busy;
} tr_shm_buf_t;

typedef struct {
    struct wl_output *output;
    uint32_t name;
    int scale;
} tr_output_info_t;

typedef struct {
    tr_gfx_t gfx;
    tr_panel_config_t cfg;

    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *decoration_mgr;
    struct wp_fractional_scale_manager_v1 *fractional_scale_mgr;
    struct wp_viewporter *viewporter;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    struct zxdg_toplevel_decoration_v1 *toplevel_decoration;
    struct wp_fractional_scale_v1 *fractional_scale;
    struct wp_viewport *viewport;
    uint32_t pending_decoration_mode;
    bool has_pending_decoration_mode;

    struct wl_cursor_theme *cursor_theme;
    struct wl_surface *cursor_surface;
    uint32_t pointer_enter_serial;
    int cursor_scale;
    bool cursor_is_pointer;

    tr_output_info_t outputs[8];
    size_t output_count;
    int scale;
    uint32_t scale_120;

    tr_shm_buf_t bufs[2];
    int width;
    int height;
    int pref_w;
    int pref_h;
    bool compositor_sized;
    bool is_hypr_session;
    bool configured;
    bool running;
    bool dirty;

    /* Input state */
    double ptr_x;
    double ptr_y;
    bool ptr_inside;
    double scroll_y;
    tr_hit_t hovered;
    tr_hit_t pressed;
    uint32_t kbd_mods;

    /* Live Omarchy theme inotify */
    int inotify_fd;
    int wd_omarchy;
    int wd_current;
    int wd_theme;
    char config_base[PATH_MAX];

    /* UI state */
    tr_omarchy_theme_t theme;
    tr_palette_t pal;
    tr_panel_state_t state;
    tr_layout_t layout;
    int64_t last_refresh_ms;

    /* Async peer discovery (/api/device probing via shared tr_curl) */
    pthread_t probe_thread;
    pthread_mutex_t probe_mu;
    bool probe_mu_init;
    atomic_bool probe_stop;
    bool probe_thread_active;
    bool probe_done;
    bool probe_has_result;
    tr_panel_peer_t probe_result[TR_TS_MAX_PEERS];
    size_t probe_result_count;
    int64_t next_probe_ms;

    /* Async Wake-on-LAN worker */
    pthread_t wake_thread;
    pthread_mutex_t wake_mu;
    bool wake_mu_init;
    bool wake_thread_active;
    bool wake_done;
    char wake_peer_id[128];
    char wake_peer_dns[256];
    char wake_feedback[96];
    bool wake_is_err;
    int wake_evfd;

    /* Async live-state refresh worker */
    pthread_t refresh_thread;
    pthread_mutex_t refresh_mu;
    bool refresh_mu_init;
    bool refresh_thread_active;
    bool refresh_done;
    bool refresh_queued;
    uint64_t refresh_gen;
    uint64_t refresh_start_gen;
    tr_panel_state_t *refresh_result;

    /* Async update launcher worker */
    pthread_t update_thread;
    pthread_mutex_t update_mu;
    bool update_mu_init;
    bool update_thread_active;
    bool update_done;
    char update_toast[96];

    /* Async Launch-at-Login toggle worker */
    pthread_t autostart_thread;
    pthread_mutex_t autostart_mu;
    bool autostart_mu_init;
    bool autostart_thread_active;
    bool autostart_done;
    bool autostart_target;
    bool autostart_ok;

    /* Non-blocking wl-copy / AI helper child watchers */
    struct {
        pid_t pid;
        int kind;
        uint32_t gen;
        char peer_id[128];
        int64_t deadline_ms;
    } pending_clips[4];

    struct {
        bool active;
        uint32_t gen;
        bool copy_done;
        bool copy_ok;
        bool term_done;
        bool term_ok;
        char cli[32];
    } pending_ai_fix;
} tr_wl_panel_t;

void tr_panel_start_peer_probe_async(tr_wl_panel_t *p);
void tr_panel_poll_peer_probe_result(tr_wl_panel_t *p);
void tr_panel_start_refresh_async(tr_wl_panel_t *p);
void tr_panel_invalidate_refresh(tr_wl_panel_t *p);
void tr_panel_poll_refresh_result(tr_wl_panel_t *p);
void tr_panel_cleanup_refresh(tr_wl_panel_t *p);

bool tr_panel_gfx_load(tr_gfx_t *g);
void tr_panel_gfx_unload(tr_gfx_t *g);

void tr_panel_show_toast(tr_wl_panel_t *p, const char *msg, int64_t duration_ms);
void tr_panel_poll_pending_clips(tr_wl_panel_t *p, int64_t now, bool *any_pending);
void tr_panel_cleanup_pending_clips(tr_wl_panel_t *p);
void tr_panel_poll_wake_result(tr_wl_panel_t *p, int64_t now);
void tr_panel_cleanup_wake(tr_wl_panel_t *p);
void tr_panel_poll_update_result(tr_wl_panel_t *p);
void tr_panel_cleanup_update(tr_wl_panel_t *p);
void tr_panel_poll_autostart_result(tr_wl_panel_t *p);
void tr_panel_cleanup_autostart(tr_wl_panel_t *p);
void tr_panel_action_copy_url(tr_wl_panel_t *p);
void tr_panel_action_copy_direct_url(tr_wl_panel_t *p);
void tr_panel_relayout(tr_wl_panel_t *p);
void tr_panel_sync_size_limits(tr_wl_panel_t *p);
void tr_panel_action_commit_port_edit(tr_wl_panel_t *p);
void tr_panel_handle_click(tr_wl_panel_t *p, tr_hit_t hit);

extern const struct xdg_surface_listener tr_panel_xdg_surface_listener;
extern const struct xdg_toplevel_listener tr_panel_xdg_toplevel_listener;
extern const struct zxdg_toplevel_decoration_v1_listener tr_panel_decoration_listener;
extern const struct wl_surface_listener tr_panel_surface_listener;
extern const struct wl_registry_listener tr_panel_registry_listener;
bool tr_panel_wayland_connect(tr_wl_panel_t *p);
bool tr_panel_wayland_create_window(tr_wl_panel_t *p);
void tr_panel_wayland_destroy_window(tr_wl_panel_t *p);
void tr_panel_wayland_disconnect(tr_wl_panel_t *p);
void tr_panel_compute_buffer_size(int logical_w, int logical_h,
                                  int int_scale, uint32_t scale_120,
                                  bool has_viewport,
                                  int *out_phys_w, int *out_phys_h,
                                  double *out_sx, double *out_sy,
                                  bool *out_use_viewport);
int tr_panel_cursor_applied_scale(uint32_t img_w, uint32_t img_h, int desired_scale);
void tr_panel_fractional_attach(tr_wl_panel_t *p);
void tr_panel_fractional_detach(tr_wl_panel_t *p);
void tr_panel_fractional_disconnect(tr_wl_panel_t *p);
void tr_panel_apply_surface_scale(tr_wl_panel_t *p, bool use_viewport);
void tr_panel_apply_window_geometry_and_input(tr_wl_panel_t *p);
void tr_panel_theme_watch_init(tr_wl_panel_t *p);
void tr_panel_theme_watch_handle(tr_wl_panel_t *p);
void tr_panel_inject_pointer_motion(tr_wl_panel_t *p, double sx, double sy);
void tr_panel_inject_pointer_button(tr_wl_panel_t *p, bool pressed);
void tr_panel_inject_pointer_axis(tr_wl_panel_t *p, double delta);
void tr_panel_inject_keyboard_key(tr_wl_panel_t *p, uint32_t key);
void tr_panel_inject_toplevel_configure(tr_wl_panel_t *p, int32_t width, int32_t height);
void tr_panel_fuzz_step(tr_wl_panel_t *p, uint64_t *rng);

#define TR_KEY_ESC       1
#define TR_KEY_1         2
#define TR_KEY_9         10
#define TR_KEY_0         11
#define TR_KEY_BACKSPACE 14
#define TR_KEY_Q         16
#define TR_KEY_R         19
#define TR_KEY_ENTER     28
#define TR_KEY_C         46
#define TR_KEY_F5        63
#define TR_KEY_KP7       71
#define TR_KEY_KP8       72
#define TR_KEY_KP9       73
#define TR_KEY_KP4       75
#define TR_KEY_KP5       76
#define TR_KEY_KP6       77
#define TR_KEY_KP1       79
#define TR_KEY_KP2       80
#define TR_KEY_KP3       81
#define TR_KEY_KP0       82
#define TR_KEY_KPENTER   96
