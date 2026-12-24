#pragma once

#include "tr_wayland_dnd.h"
#include "tr_json.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

enum {
    TR_DND_BTN_LEFT            = 0x110,
    TR_DND_MAX_OUTPUTS         = 16,
    TR_DND_OVERLAY_SIZE        = 8,
    TR_DND_TOTAL_TIMEOUT_MS    = 1500,
    TR_DND_CONFIG_TIMEOUT_MS   = 300,
    TR_DND_ENTER_TIMEOUT_MS    = 200,
    TR_DND_PRESS_TIMEOUT_MS    = 300,
    TR_DND_HOVER_SETTLE_MS     = 120,
    TR_DND_SEND_TIMEOUT_MS     = 250,
    TR_DND_PENDING_REAPER_MS   = 10000,
    TR_DND_HYPR_TIMEOUT_MS     = 400,
    TR_DND_HYPR_MAX_JSON       = 512 * 1024,
};

typedef struct {
    struct wl_output *output;
    uint32_t global_name;
    char name[64];
    int mode_w;
    int mode_h;
    int scale;
    int transform;
} dnd_output_t;

typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_data_device_manager *ddm;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct zwlr_virtual_pointer_manager_v1 *vptr_mgr;
    uint32_t vptr_mgr_ver;

    dnd_output_t outputs[TR_DND_MAX_OUTPUTS];
    size_t output_count;

    struct wl_pointer *pointer;
    struct wl_data_device *data_device;
    struct zwlr_virtual_pointer_v1 *vptr;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wl_buffer *buffer;
    struct wl_data_source *data_source;

    char *uri_list;
    size_t uri_len;

    bool configured;
    bool entered;
    bool drag_started;
    bool send_ok;
    bool dropped;
    bool finished;
    bool cancelled;
    bool done;
} dnd_ctx_t;


extern const struct wl_data_device_listener tr_dnd_dd_listener;
extern const struct zwlr_layer_surface_v1_listener tr_dnd_ls_listener;
extern const struct wl_registry_listener tr_dnd_reg_listener;

uint64_t tr_dnd_monotonic_ms(void);
