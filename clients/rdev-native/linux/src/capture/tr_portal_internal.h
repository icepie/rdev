#pragma once

#include "tr_portal_session.h"
#include "input/tr_input_xkb.h"

#include <pthread.h>
#include <stdatomic.h>

#ifdef TAILREMOTE_HAS_SDBUS
#include <systemd/sd-bus.h>
#endif

#define TR_PORTAL_DEST       "org.freedesktop.portal.Desktop"
#define TR_PORTAL_PATH       "/org/freedesktop/portal/desktop"
#define TR_PORTAL_IFACE_RD   "org.freedesktop.portal.RemoteDesktop"
#define TR_PORTAL_IFACE_SC   "org.freedesktop.portal.ScreenCast"
#define TR_PORTAL_IFACE_REQ  "org.freedesktop.portal.Request"
#define TR_PORTAL_IFACE_SESS "org.freedesktop.portal.Session"

#define TR_PORTAL_SRC_MONITOR    1u
#define TR_PORTAL_SRC_VIRTUAL    4u
#define TR_PORTAL_TOKEN_MAX      512
#define TR_PORTAL_MAX_CLOSED_CBS 16

typedef struct {
    tr_portal_closed_cb cb;
    void *userdata;
} tr_portal_closed_entry_t;

enum tr_portal_input {
    TR_PORTAL_ABSOLUTE, TR_PORTAL_RELATIVE, TR_PORTAL_BUTTON,
    TR_PORTAL_SCROLL, TR_PORTAL_DISCRETE, TR_PORTAL_KEYCODE, TR_PORTAL_KEYSYM,
};

enum tr_eis_device {
    TR_EIS_ABSOLUTE, TR_EIS_RELATIVE, TR_EIS_BUTTON, TR_EIS_SCROLL, TR_EIS_KEYBOARD,
    TR_EIS_DEVICE_COUNT,
};

struct tr_portal_session {
    struct tr_portal_session_base base;
    atomic_int refcount;
    pthread_mutex_t mu;
    pthread_mutex_t cb_mu;
    pthread_mutex_t monitor_join_mu;
    atomic_bool open;
    bool is_virtual;
    bool revoked;
    bool closed_notified;
    char session_handle[256];
    char mapping_id[128];
    bool has_stream_pos;
    int32_t stream_x;
    int32_t stream_y;
    struct ei *eis;
    struct ei_device *eis_devices[TR_EIS_DEVICE_COUNT];
    tr_xkb_t eis_xkb;
    uint64_t eis_keys[4];
    uint32_t eis_mod_masks[8];
    uint32_t eis_sequence;
    int pw_fd;
    uint32_t stream_node_id;
    atomic_uint_fast64_t stream_size_packed;
    tr_portal_closed_entry_t closed_cbs[TR_PORTAL_MAX_CLOSED_CBS];
    int monitor_wake_fd;
    pthread_t monitor_thread;
    bool monitor_started;
    bool monitor_joined;
    atomic_bool monitor_stop;
#ifdef TAILREMOTE_HAS_SDBUS
    sd_bus *bus;
    sd_bus_slot *closed_slot;
#endif
};

typedef struct tr_portal_output_info {
    const char *name;
    const char *xdg_name;
    bool has_logical_pos;
    int32_t logical_x;
    int32_t logical_y;
    bool has_logical_size;
    int32_t logical_w;
    int32_t logical_h;
} tr_portal_output_info_t;

int tr_portal_match_output(const tr_portal_output_info_t *outputs,
                           int count,
                           const char *mapping_id,
                           bool has_pos,
                           int32_t pos_x,
                           int32_t pos_y);

bool tr_portal_token_load_at(const char *path, char *out, size_t cap);
bool tr_portal_token_save_at(const char *path, const char *token);
void tr_portal_token_clear_at(const char *path);

void tr_portal_monitor_start(tr_portal_session_t *ps);
void tr_portal_monitor_wake(tr_portal_session_t *ps);
void tr_portal_monitor_stop(tr_portal_session_t *ps);
void tr_portal_session_notify_closed(tr_portal_session_t *ps);

#ifdef TAILREMOTE_HAS_SDBUS
extern const tr_portal_input_ops_t tr_portal_sdbus_input_ops;
#endif

bool tr_portal_eis_open(tr_portal_session_t *ps);
void tr_portal_eis_close(tr_portal_session_t *ps);
void tr_portal_eis_dispatch(tr_portal_session_t *ps);
int tr_portal_eis_fd(tr_portal_session_t *ps);
int tr_portal_eis_input(tr_portal_session_t *ps, enum tr_portal_input op,
                        double x, double y, int32_t code, uint32_t state);
