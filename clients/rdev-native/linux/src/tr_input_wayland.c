#include "tr_input_wayland_internal.h"
#ifdef TAILREMOTE_HAS_X11
#include "x11/tr_x11.h"
#endif
/* Linux evdev mouse button codes (<linux/input-event-codes.h>) */
enum {
    TR_BTN_LEFT   = 0x110,
    TR_BTN_RIGHT  = 0x111,
    TR_BTN_MIDDLE = 0x112,
    TR_BTN_SIDE   = 0x113,
    TR_BTN_EXTRA  = 0x114,
};

static uint32_t dom_button_to_evdev(uint32_t button_index) {
    switch (button_index) {
    case 0: return TR_BTN_LEFT;
    case 1: return TR_BTN_MIDDLE;
    case 2: return TR_BTN_RIGHT;
    case 3: return TR_BTN_SIDE;
    case 4: return TR_BTN_EXTRA;
    default: return 0;
    }
}

uint32_t tr_input_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL);
}

static void release_held_buttons_locked(struct tr_input *in) {
    if (!in || !in->vptr || in->held_buttons == 0) {
        return;
    }
    const uint32_t ts = tr_input_now_ms();
    for (uint32_t idx = 0; idx <= 4u; ++idx) {
        if (in->held_buttons & (1u << idx)) {
            const uint32_t code = dom_button_to_evdev(idx);
            if (code != 0) {
                zwlr_virtual_pointer_v1_button(
                    in->vptr, ts, code, WL_POINTER_BUTTON_STATE_RELEASED);
            }
        }
    }
    in->held_buttons = 0;
    zwlr_virtual_pointer_v1_frame(in->vptr);
}

static void rebind_virtual_pointer_locked(struct tr_input *in) {
    if (!in || !in->vptr_mgr) {
        return;
    }

    tr_input_output_t *target =
        (in->vptr_mgr_version >= 2u) ? tr_input_find_target_output_locked(in) : NULL;
    const bool want_pinned = (target != NULL);
    const uint32_t want_global = target ? target->global_name : 0u;

    if (in->vptr && in->bound_to_output == want_pinned &&
        (!want_pinned || in->bound_output_global == want_global)) {
        return;
    }

    if (in->vptr) {
        release_held_buttons_locked(in);
        zwlr_virtual_pointer_v1_destroy(in->vptr);
        in->vptr = NULL;
        in->bound_to_output = false;
        in->bound_output_global = 0u;
    }

    if (want_pinned) {
        in->vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
            in->vptr_mgr, in->seat, target->output);
        if (in->vptr) {
            in->bound_to_output = true;
            in->bound_output_global = target->global_name;
        }
    } else {
        in->vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
            in->vptr_mgr, in->seat);
        in->bound_to_output = false;
        in->bound_output_global = 0u;
    }

    if (in->display) {
        wl_display_flush(in->display);
    }
}

static void release_seat_keyboard_locked(struct tr_input *in) {
    if (!in || !in->seat_kbd) {
        return;
    }
    if (in->seat_version >= 3u) {
        wl_keyboard_release(in->seat_kbd);
    } else {
        wl_keyboard_destroy(in->seat_kbd);
    }
    in->seat_kbd = NULL;
}

static void seat_handle_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    struct tr_input *in = (struct tr_input *)data;
    if (!in) {
        return;
    }
    if (caps & WL_SEAT_CAPABILITY_KEYBOARD) {
        if (!in->seat_kbd) {
            in->seat_kbd = wl_seat_get_keyboard(seat);
            if (in->seat_kbd) {
                wl_keyboard_add_listener(in->seat_kbd, &tr_input_keyboard_listener, in);
                in->seat_kbd_added = true;
            }
        }
    } else if (in->seat_kbd) {
        release_seat_keyboard_locked(in);
    }
}

static void seat_handle_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener k_seat_listener = {
    .capabilities = seat_handle_capabilities,
    .name         = seat_handle_name,
};

static void sync_hypr_group_locked(struct tr_input *in, bool mark_dirty) {
    if (!in || in->xkb.num_layouts <= 1u) {
        return;
    }
    uint32_t grp = 0u;
    if (tr_input_hypr_query_active_group(&in->hypr, &grp) &&
        tr_xkb_set_group(&in->xkb, grp, in->pressed_keys)) {
        in->active_group = in->xkb.active_group;
        if (mark_dirty) {
            in->mods_dirty = true;
        }
    }
}

void tr_input_sync_events_locked(struct tr_input *in, bool force_roundtrip, bool poll_hypr) {
    if (!in || !in->display) {
        return;
    }

    if (force_roundtrip) {
        for (int i = 0; i < 3; ++i) {
            in->new_output_added = false;
            in->seat_bound = false;
            in->seat_kbd_added = false;
            wl_display_roundtrip(in->display);
            if (!in->new_output_added && !in->seat_bound && !in->seat_kbd_added) {
                break;
            }
        }
        return;
    }

    if (wl_display_prepare_read(in->display) == 0) {
        struct pollfd pfd;
        pfd.fd = wl_display_get_fd(in->display);
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
            if (wl_display_read_events(in->display) == 0) {
                wl_display_dispatch_pending(in->display);
            }
        } else {
            wl_display_cancel_read(in->display);
        }
    } else {
        wl_display_dispatch_pending(in->display);
    }

    if (in->new_output_added || in->seat_bound || in->seat_kbd_added) {
        in->new_output_added = false;
        in->seat_bound = false;
        in->seat_kbd_added = false;
        wl_display_roundtrip(in->display);
    }

    if (in->outputs_dirty || !in->vptr) {
        in->outputs_dirty = false;
        rebind_virtual_pointer_locked(in);
    }

    if ((poll_hypr || in->keymap_dirty) && in->xkb.num_layouts > 1u) {
        if (in->hypr.event_fd < 0 && !in->hypr.probed_dir) {
            tr_input_hypr_open_events(&in->hypr);
        }
        if (tr_input_hypr_poll_events(&in->hypr)) {
            sync_hypr_group_locked(in, true);
        }
    }

    bool need_flush = false;
    if (in->vkbd && in->keymap_dirty) {
        in->keymap_dirty = false;
        if (tr_input_upload_xkb_keymap(in) == 0) {
            if (in->xkb.num_layouts > 1u) {
                tr_input_hypr_open_events(&in->hypr);
                sync_hypr_group_locked(in, false);
            }
            in->mods_dirty = true;
            need_flush = true;
        }
    }

    if (in->vkbd && in->mods_dirty) {
        in->mods_dirty = false;
        uint32_t dep = in->mods_depressed;
        uint32_t lat = in->mods_latched;
        uint32_t lock = in->mods_locked;
        uint32_t grp = in->active_group;
        if (in->xkb.state) {
            tr_xkb_serialize(&in->xkb, in->pressed_keys, 0u, false, &dep, &lat, &lock, &grp);
        }
        tr_input_push_modifiers_locked(in, dep, lat, lock, grp, true);
        need_flush = true;
    }

    if (need_flush) {
        wl_display_flush(in->display);
    }
}

static void registry_handle_global(void *data, struct wl_registry *registry,
                                   uint32_t name, const char *interface,
                                   uint32_t version) {
    struct tr_input *in = (struct tr_input *)data;

    if (strcmp(interface, wl_seat_interface.name) == 0 && !in->seat) {
        uint32_t v = version < 9u ? version : 9u;
        in->seat = (struct wl_seat *)wl_registry_bind(registry, name, &wl_seat_interface, v);
        if (in->seat) {
            in->seat_version = v;
            wl_seat_add_listener(in->seat, &k_seat_listener, in);
            in->seat_bound = true;
        }
    } else if (strcmp(interface, wl_compositor_interface.name) == 0 && !in->compositor) {
        uint32_t v = version < 4u ? version : 4u;
        in->compositor = (struct wl_compositor *)wl_registry_bind(
            registry, name, &wl_compositor_interface, v);
    } else if (strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name) == 0 &&
               !in->vptr_mgr) {
        uint32_t v = version < 2u ? version : 2u;
        in->vptr_mgr = (struct zwlr_virtual_pointer_manager_v1 *)wl_registry_bind(
            registry, name, &zwlr_virtual_pointer_manager_v1_interface, v);
        in->vptr_mgr_version = v;
    } else if (strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name) == 0 &&
               !in->vkbd_mgr) {
        in->vkbd_mgr = (struct zwp_virtual_keyboard_manager_v1 *)wl_registry_bind(
            registry, name, &zwp_virtual_keyboard_manager_v1_interface, 1u);
    } else if (strcmp(interface, zwp_idle_inhibit_manager_v1_interface.name) == 0 &&
               !in->idle_mgr) {
        in->idle_mgr = (struct zwp_idle_inhibit_manager_v1 *)wl_registry_bind(
            registry, name, &zwp_idle_inhibit_manager_v1_interface, 1u);
    } else if (strcmp(interface, zxdg_output_manager_v1_interface.name) == 0) {
        tr_input_bind_xdg_output_mgr_locked(in, registry, name, version);
    } else if (strcmp(interface, wl_output_interface.name) == 0) {
        tr_input_bind_output_locked(in, registry, name, version);
    }
}

static void on_bound_output_removed(struct tr_input *in) {
    if (in->vptr) {
        release_held_buttons_locked(in);
        zwlr_virtual_pointer_v1_destroy(in->vptr);
        in->vptr = NULL;
    }
    in->bound_to_output = false;
    in->bound_output_global = 0u;
}

static void registry_handle_global_remove(void *data, struct wl_registry *registry,
                                          uint32_t name) {
    (void)registry;
    tr_input_remove_output_locked((struct tr_input *)data, name, on_bound_output_removed);
}

static const struct wl_registry_listener k_registry_listener = {
    .global = registry_handle_global,
    .global_remove = registry_handle_global_remove,
};

tr_input_t *tr_input_create_for_display(const char *display_id) {
    struct tr_input *in = (struct tr_input *)calloc(1, sizeof(*in));
    if (!in) {
        return NULL;
    }

    if (display_id && display_id[0]) {
        snprintf(in->target_output_name, sizeof(in->target_output_name), "%s", display_id);
    }

    if (pthread_mutex_init(&in->lock, NULL) != 0) {
        free(in);
        return NULL;
    }

#ifdef TAILREMOTE_HAS_X11
    if (tr_x11_active()) {
        in->x11 = tr_x11_input_create(display_id);
        if (in->x11) return in;
        pthread_mutex_destroy(&in->lock);
        free(in);
        return NULL;
    }
#endif
    in->display = wl_display_connect(NULL);
    if (!in->display) {
        pthread_mutex_destroy(&in->lock);
        free(in);
        return NULL;
    }

    in->registry = wl_display_get_registry(in->display);
    if (!in->registry) {
        wl_display_disconnect(in->display);
        pthread_mutex_destroy(&in->lock);
        free(in);
        return NULL;
    }

    tr_xkb_init(&in->xkb);
    tr_input_hypr_init(&in->hypr);
    tr_input_portal_init(&in->portal);

    wl_registry_add_listener(in->registry, &k_registry_listener, in);
    tr_input_sync_events_locked(in, true, false);
    in->outputs_dirty = false;

    rebind_virtual_pointer_locked(in);

    tr_input_ensure_default_keymap(in);
    if (in->xkb.num_layouts > 1u) {
        sync_hypr_group_locked(in, false);
        tr_input_hypr_open_events(&in->hypr);
    }

    if (in->vkbd_mgr && in->seat) {
        in->vkbd = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
            in->vkbd_mgr, in->seat);
        if (in->vkbd) {
            in->keymap_dirty = false;
            if (tr_input_upload_xkb_keymap(in) != 0) {
                zwp_virtual_keyboard_v1_destroy(in->vkbd);
                in->vkbd = NULL;
            } else if (in->active_group != 0u) {
                tr_input_push_modifiers_locked(in, 0u, 0u, 0u, in->active_group, true);
            }
        }
    }

    wl_display_roundtrip(in->display);
    return in;
}

tr_input_t *tr_input_create(void) {
    return tr_input_create_for_display(NULL);
}

void tr_input_set_output(tr_input_t *in, const char *display_id) {
    if (!in) {
        return;
    }
#ifdef TAILREMOTE_HAS_X11
    if (in->x11) {
        tr_x11_input_set_output(in->x11, display_id);
        return;
    }
#endif

    pthread_mutex_lock(&in->lock);
    if (display_id && display_id[0]) {
        snprintf(in->target_output_name, sizeof(in->target_output_name), "%s", display_id);
    } else {
        in->target_output_name[0] = '\0';
    }
    if (in->display) {
        tr_input_sync_events_locked(in, true, false);
        in->outputs_dirty = false;
        rebind_virtual_pointer_locked(in);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_set_portal_session(tr_input_t *in, struct tr_portal_session *portal) {
    if (!in) {
        return;
    }
#ifdef TAILREMOTE_HAS_X11
    if (in->x11) return;
#endif
    pthread_mutex_lock(&in->lock);
    if (portal) {
        const struct tr_portal_session_base *base = (const struct tr_portal_session_base *)portal;
        tr_input_portal_attach(&in->portal, base->ops, portal);
    } else {
        tr_input_portal_detach(&in->portal);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_destroy(tr_input_t *in) {
    if (!in) {
        return;
    }
#ifdef TAILREMOTE_HAS_X11
    if (in->x11) {
        tr_x11_input_destroy(in->x11);
        pthread_mutex_destroy(&in->lock);
        free(in);
        return;
    }
#endif

    tr_input_release_all(in);

    pthread_mutex_lock(&in->lock);
    if (in->idle_inhibitor) {
        zwp_idle_inhibitor_v1_destroy(in->idle_inhibitor);
        in->idle_inhibitor = NULL;
    }
    if (in->idle_surface) {
        wl_surface_destroy(in->idle_surface);
        in->idle_surface = NULL;
    }
    if (in->vptr) {
        zwlr_virtual_pointer_v1_destroy(in->vptr);
        in->vptr = NULL;
    }
    in->bound_to_output = false;
    in->bound_output_global = 0u;
    tr_input_destroy_outputs_locked(in);
    if (in->vkbd) {
        zwp_virtual_keyboard_v1_destroy(in->vkbd);
        in->vkbd = NULL;
    }
    if (in->vptr_mgr) {
        zwlr_virtual_pointer_manager_v1_destroy(in->vptr_mgr);
        in->vptr_mgr = NULL;
    }
    if (in->vkbd_mgr) {
        zwp_virtual_keyboard_manager_v1_destroy(in->vkbd_mgr);
        in->vkbd_mgr = NULL;
    }
    if (in->idle_mgr) {
        zwp_idle_inhibit_manager_v1_destroy(in->idle_mgr);
        in->idle_mgr = NULL;
    }
    if (in->compositor) {
        wl_compositor_destroy(in->compositor);
        in->compositor = NULL;
    }
    release_seat_keyboard_locked(in);
    if (in->seat) {
        if (in->seat_version >= 5u) {
            wl_seat_release(in->seat);
        } else {
            wl_seat_destroy(in->seat);
        }
        in->seat = NULL;
    }
    tr_input_portal_detach(&in->portal);
    tr_input_hypr_close(&in->hypr);
    tr_xkb_destroy(&in->xkb);
    if (in->registry) {
        wl_registry_destroy(in->registry);
        in->registry = NULL;
    }
    if (in->display) {
        wl_display_flush(in->display);
        wl_display_disconnect(in->display);
        in->display = NULL;
    }
    pthread_mutex_unlock(&in->lock);

    pthread_mutex_destroy(&in->lock);
    free(in);
}

void tr_input_mouse_move(tr_input_t *in, double norm_x, double norm_y) {
    if (!in) {
        return;
    }
#ifdef TAILREMOTE_HAS_X11
    if (in->x11) {
        tr_x11_input_move(in->x11, norm_x, norm_y);
        return;
    }
#endif

    if (!isfinite(norm_x)) norm_x = 0.0;
    if (!isfinite(norm_y)) norm_y = 0.0;
    if (norm_x < 0.0) norm_x = 0.0;
    if (norm_x > 1.0) norm_x = 1.0;
    if (norm_y < 0.0) norm_y = 0.0;
    if (norm_y > 1.0) norm_y = 1.0;

    const uint32_t x = (uint32_t)(norm_x * 65535.0 + 0.5);
    const uint32_t y = (uint32_t)(norm_y * 65535.0 + 0.5);

    pthread_mutex_lock(&in->lock);
    tr_input_sync_events_locked(in, false, false);
    if (in->vptr && in->display) {
        zwlr_virtual_pointer_v1_motion_absolute(in->vptr, tr_input_now_ms(), x, y, 65535u, 65535u);
        zwlr_virtual_pointer_v1_frame(in->vptr);
        wl_display_flush(in->display);
    } else if (tr_input_portal_is_active(&in->portal)) {
        tr_input_portal_mouse_move(&in->portal, norm_x, norm_y);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_mouse_button(tr_input_t *in, uint32_t button_index, bool down) {
    if (!in || button_index > 4u) {
        return;
    }
#ifdef TAILREMOTE_HAS_X11
    if (in->x11) {
        tr_x11_input_button(in->x11, button_index, down);
        return;
    }
#endif

    const uint32_t code = dom_button_to_evdev(button_index);
    if (code == 0) {
        return;
    }

    pthread_mutex_lock(&in->lock);
    tr_input_sync_events_locked(in, false, false);
    if (in->vptr && in->display) {
        const uint32_t bit = 1u << button_index;
        if (down) {
            in->held_buttons |= bit;
        } else {
            in->held_buttons &= ~bit;
        }
        zwlr_virtual_pointer_v1_button(
            in->vptr,
            tr_input_now_ms(),
            code,
            down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
        zwlr_virtual_pointer_v1_frame(in->vptr);
        wl_display_flush(in->display);
    } else if (tr_input_portal_is_active(&in->portal)) {
        tr_input_portal_mouse_button(&in->portal, button_index, down);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_mouse_wheel(tr_input_t *in, double dx, double dy) {
    if (!in) {
        return;
    }
#ifdef TAILREMOTE_HAS_X11
    if (in->x11) {
        tr_x11_input_wheel(in->x11, dx, dy);
        return;
    }
#endif

    if (!isfinite(dx)) dx = 0.0;
    if (!isfinite(dy)) dy = 0.0;
    if (dx == 0.0 && dy == 0.0) {
        return;
    }

    if (dx < -10000.0) dx = -10000.0;
    if (dx >  10000.0) dx =  10000.0;
    if (dy < -10000.0) dy = -10000.0;
    if (dy >  10000.0) dy =  10000.0;

    pthread_mutex_lock(&in->lock);
    tr_input_sync_events_locked(in, false, false);
    if (in->vptr && in->display) {
        const uint32_t ts = tr_input_now_ms();
        zwlr_virtual_pointer_v1_axis_source(in->vptr, WL_POINTER_AXIS_SOURCE_CONTINUOUS);
        if (dy != 0.0) {
            zwlr_virtual_pointer_v1_axis(in->vptr, ts,
                                         WL_POINTER_AXIS_VERTICAL_SCROLL,
                                         wl_fixed_from_double(dy));
        }
        if (dx != 0.0) {
            zwlr_virtual_pointer_v1_axis(in->vptr, ts,
                                         WL_POINTER_AXIS_HORIZONTAL_SCROLL,
                                         wl_fixed_from_double(dx));
        }
        zwlr_virtual_pointer_v1_frame(in->vptr);
        wl_display_flush(in->display);
    } else if (tr_input_portal_is_active(&in->portal)) {
        tr_input_portal_mouse_wheel(&in->portal, dx, dy);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_magnify(tr_input_t *in, tr_magnify_phase_t phase,
                      bool has_pos, double norm_x, double norm_y, double amount) {
    if (!in) {
        return;
    }
#ifdef TAILREMOTE_HAS_X11
    if (in->x11) {
        if (has_pos) tr_x11_input_move(in->x11, norm_x, norm_y);
        if (phase != TR_MAGNIFY_END && isfinite(amount)) {
            tr_x11_input_key(in->x11, TR_KEY_LEFTCTRL, true, 0);
            tr_x11_input_wheel(in->x11, 0, -amount * 100);
            tr_x11_input_key(in->x11, TR_KEY_LEFTCTRL, false, 0);
        }
        return;
    }
#endif

    pthread_mutex_lock(&in->lock);
    tr_input_sync_events_locked(in, false, false);
    if (!in->vptr && tr_input_portal_is_active(&in->portal)) {
        tr_input_portal_magnify(&in->portal, phase, has_pos, norm_x, norm_y, amount);
        pthread_mutex_unlock(&in->lock);
        return;
    }
    bool need_flush = false;

    if (phase == TR_MAGNIFY_END) {
        if (tr_input_set_magnify_ctrl_locked(in, false)) {
            need_flush = true;
        }
        in->magnify_active = false;
    } else if (phase == TR_MAGNIFY_BEGIN || phase == TR_MAGNIFY_CHANGE) {
        if (has_pos && isfinite(norm_x) && isfinite(norm_y) && in->vptr && in->display) {
            if (norm_x < 0.0) norm_x = 0.0;
            if (norm_x > 1.0) norm_x = 1.0;
            if (norm_y < 0.0) norm_y = 0.0;
            if (norm_y > 1.0) norm_y = 1.0;
            const uint32_t x = (uint32_t)(norm_x * 65535.0 + 0.5);
            const uint32_t y = (uint32_t)(norm_y * 65535.0 + 0.5);
            zwlr_virtual_pointer_v1_motion_absolute(
                in->vptr, tr_input_now_ms(), x, y, 65535u, 65535u);
            zwlr_virtual_pointer_v1_frame(in->vptr);
            need_flush = true;
        }
        in->magnify_active = true;
        if (tr_input_set_magnify_ctrl_locked(in, true)) {
            need_flush = true;
        }
        if (isfinite(amount) && amount != 0.0 && in->vptr && in->display) {
            if (amount < -4.0) amount = -4.0;
            if (amount >  4.0) amount =  4.0;
            const double dy = -amount * 100.0;
            const uint32_t ts = tr_input_now_ms();
            zwlr_virtual_pointer_v1_axis_source(in->vptr, WL_POINTER_AXIS_SOURCE_CONTINUOUS);
            zwlr_virtual_pointer_v1_axis(in->vptr, ts,
                                         WL_POINTER_AXIS_VERTICAL_SCROLL,
                                         wl_fixed_from_double(dy));
            zwlr_virtual_pointer_v1_frame(in->vptr);
            need_flush = true;
        }
    }

    if (need_flush && in->display) {
        wl_display_flush(in->display);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_release_all(tr_input_t *in) {
    if (!in) {
        return;
    }
#ifdef TAILREMOTE_HAS_X11
    if (in->x11) {
        tr_x11_input_release_all(in->x11);
        return;
    }
#endif

    pthread_mutex_lock(&in->lock);
    if (in->display) {
        const uint32_t ts = tr_input_now_ms();
        bool need_flush = false;

        if (in->vptr && in->held_buttons != 0) {
            release_held_buttons_locked(in);
            need_flush = true;
        }

        if (in->vkbd) {
            if (in->magnify_synth_ctrl) {
                if (!tr_input_key_bitset_get(in->pressed_keys, TR_KEY_LEFTCTRL)) {
                    zwp_virtual_keyboard_v1_key(
                        in->vkbd, ts, TR_KEY_LEFTCTRL, WL_KEYBOARD_KEY_STATE_RELEASED);
                    need_flush = true;
                }
                in->magnify_synth_ctrl = false;
            }
            for (uint32_t keycode = 0; keycode < 256u; ++keycode) {
                if (tr_input_key_bitset_get(in->pressed_keys, keycode)) {
                    zwp_virtual_keyboard_v1_key(
                        in->vkbd, ts, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
                    tr_input_key_bitset_set(in->pressed_keys, keycode, false);
                    need_flush = true;
                }
            }
            tr_xkb_reset_state(&in->xkb);
            if (in->mods_depressed != 0u || in->mods_latched != 0u || in->mods_locked != 0u) {
                in->mods_depressed = 0u;
                in->mods_latched = 0u;
                in->mods_locked = 0u;
                zwp_virtual_keyboard_v1_modifiers(in->vkbd, 0u, 0u, 0u, in->active_group);
                need_flush = true;
            }
        }

        if (need_flush) {
            wl_display_flush(in->display);
        }
    }
    in->magnify_active = false;
    in->magnify_synth_ctrl = false;
    tr_input_portal_release_all(&in->portal);
    pthread_mutex_unlock(&in->lock);
}

void tr_input_set_idle_inhibit(tr_input_t *in, bool active) {
    if (!in) {
        return;
    }

    pthread_mutex_lock(&in->lock);
    if (in->display && in->idle_mgr && in->compositor) {
        if (active) {
            if (!in->idle_inhibitor) {
                if (!in->idle_surface) {
                    in->idle_surface = wl_compositor_create_surface(in->compositor);
                }
                if (in->idle_surface) {
                    in->idle_inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(
                        in->idle_mgr, in->idle_surface);
                    wl_display_flush(in->display);
                }
            }
        } else {
            if (in->idle_inhibitor) {
                zwp_idle_inhibitor_v1_destroy(in->idle_inhibitor);
                in->idle_inhibitor = NULL;
                wl_display_flush(in->display);
            }
        }
    }
    pthread_mutex_unlock(&in->lock);
}
