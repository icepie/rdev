#pragma once

#include "tr_input.h"
#include "input/tr_input_hypr.h"
#include "input/tr_input_portal.h"
#include "input/tr_input_xkb.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

enum {
    TR_XKB_MOD_SHIFT = 1u << 0,
    TR_XKB_MOD_LOCK  = 1u << 1,
    TR_XKB_MOD_CTRL  = 1u << 2,
    TR_XKB_MOD_MOD1  = 1u << 3, /* Alt */
    TR_XKB_MOD_MOD2  = 1u << 4, /* NumLock */
    TR_XKB_MOD_MOD4  = 1u << 6, /* Super / Meta */
};

/* Linux evdev keycodes for modifier tracking */
enum {
    TR_KEY_LEFTCTRL   = 29,
    TR_KEY_LEFTSHIFT  = 42,
    TR_KEY_RIGHTSHIFT = 54,
    TR_KEY_LEFTALT    = 56,
    TR_KEY_CAPSLOCK   = 58,
    TR_KEY_NUMLOCK    = 69,
    TR_KEY_RIGHTCTRL  = 97,
    TR_KEY_RIGHTALT   = 100,
    TR_KEY_LEFTMETA   = 125,
    TR_KEY_RIGHTMETA  = 126,
};

#define TR_INPUT_MAX_OUTPUTS 16

typedef struct tr_input_output {
    bool in_use;
    struct tr_input *owner;
    uint32_t global_name;
    uint32_t version;
    struct wl_output *output;
    struct zxdg_output_v1 *xdg_output;
    char name[64];
    char xdg_name[64];
} tr_input_output_t;

#ifdef TAILREMOTE_HAS_X11
typedef struct tr_x11_input tr_x11_input_t;
tr_x11_input_t *tr_x11_input_create(const char *display_id);
void tr_x11_input_set_output(tr_x11_input_t *x, const char *display_id);
void tr_x11_input_move(tr_x11_input_t *x, double nx, double ny);
void tr_x11_input_button(tr_x11_input_t *x, uint32_t idx, bool down);
void tr_x11_input_wheel(tr_x11_input_t *x, double dx, double dy);
void tr_x11_input_key(tr_x11_input_t *x, uint32_t k, bool down, uint8_t mods);
void tr_x11_input_text(tr_x11_input_t *x, const char *utf8);
void tr_x11_input_release_all(tr_x11_input_t *x);
void tr_x11_input_destroy(tr_x11_input_t *x);
#endif

struct tr_input {
#ifdef TAILREMOTE_HAS_X11
    tr_x11_input_t *x11;
#endif
    pthread_mutex_t lock;

    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_seat *seat;
    uint32_t seat_version;
    struct wl_keyboard *seat_kbd;
    bool seat_bound;
    bool seat_kbd_added;
    struct wl_compositor *compositor;
    struct zxdg_output_manager_v1 *xdg_output_mgr;

    struct zwlr_virtual_pointer_manager_v1 *vptr_mgr;
    uint32_t vptr_mgr_version;
    struct zwlr_virtual_pointer_v1 *vptr;

    tr_input_output_t outputs[TR_INPUT_MAX_OUTPUTS];
    char target_output_name[64];
    bool bound_to_output;
    uint32_t bound_output_global;
    bool outputs_dirty;
    bool new_output_added;

    struct zwp_virtual_keyboard_manager_v1 *vkbd_mgr;
    struct zwp_virtual_keyboard_v1 *vkbd;

    struct zwp_idle_inhibit_manager_v1 *idle_mgr;
    struct wl_surface *idle_surface;
    struct zwp_idle_inhibitor_v1 *idle_inhibitor;

    uint32_t held_buttons;      /* bitmask by DOM button_index (0..4) */
    uint64_t pressed_keys[4];   /* bitset for Linux evdev keycodes 0..255 */
    uint32_t mods_depressed;
    uint32_t mods_latched;
    uint32_t mods_locked;
    uint32_t active_group;
    bool keymap_dirty;
    bool mods_dirty;
    bool magnify_active;
    bool magnify_synth_ctrl;
    tr_xkb_t xkb;
    tr_input_hypr_t hypr;
    tr_input_portal_t portal;
};

extern const struct wl_keyboard_listener tr_input_keyboard_listener;

uint32_t tr_input_now_ms(void);
bool tr_input_key_bitset_get(const uint64_t bits[4], uint32_t keycode);
void tr_input_key_bitset_set(uint64_t bits[4], uint32_t keycode, bool down);
void tr_input_sync_events_locked(struct tr_input *in, bool force_roundtrip, bool poll_hypr);
void tr_input_ensure_default_keymap(struct tr_input *in);
int tr_input_upload_xkb_keymap(struct tr_input *in);
void tr_input_push_modifiers_locked(struct tr_input *in, uint32_t dep, uint32_t lat,
                                    uint32_t lock, uint32_t grp, bool force);
bool tr_input_set_magnify_ctrl_locked(struct tr_input *in, bool active);
void tr_input_bind_output_locked(struct tr_input *in, struct wl_registry *registry,
                                 uint32_t name, uint32_t version);
void tr_input_bind_xdg_output_mgr_locked(struct tr_input *in, struct wl_registry *registry,
                                         uint32_t name, uint32_t version);
void tr_input_remove_output_locked(struct tr_input *in, uint32_t name,
                                   void (*on_bound_removed)(struct tr_input *));
tr_input_output_t *tr_input_find_target_output_locked(struct tr_input *in);
void tr_input_destroy_outputs_locked(struct tr_input *in);
