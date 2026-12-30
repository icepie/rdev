#include "tr_wayland_dnd_internal.h"

static void ds_target(void *data, struct wl_data_source *src, const char *mime_type) {
    (void)data;
    (void)src;
    (void)mime_type;
}

static void ds_send(void *data, struct wl_data_source *src, const char *mime_type, int32_t fd) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    (void)src;
    (void)mime_type;
    if (fd < 0) return;

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    const uint64_t deadline = tr_dnd_monotonic_ms() + TR_DND_SEND_TIMEOUT_MS;
    size_t off = 0;
    while (off < ctx->uri_len) {
        ssize_t w = write(fd, ctx->uri_list + off, ctx->uri_len - off);
        if (w > 0) {
            off += (size_t)w;
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            uint64_t now = tr_dnd_monotonic_ms();
            if (now >= deadline) break;
            struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
            int pr = poll(&pfd, 1, (int)(deadline - now));
            if (pr <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) break;
            continue;
        }
        break;
    }
    close(fd);
    if (off == ctx->uri_len) {
        ctx->send_ok = true;
    } else {
        ctx->send_ok = false;
    }
}

static void ds_cancelled(void *data, struct wl_data_source *src) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    (void)src;
    ctx->cancelled = true;
    ctx->done = true;
}

static void ds_dnd_drop_performed(void *data, struct wl_data_source *src) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    (void)src;
    ctx->dropped = true;
}

static void ds_dnd_finished(void *data, struct wl_data_source *src) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    (void)src;
    ctx->finished = true;
    ctx->done = true;
}

static void ds_action(void *data, struct wl_data_source *src, uint32_t dnd_action) {
    (void)data;
    (void)src;
    (void)dnd_action;
}

static const struct wl_data_source_listener g_ds_listener = {
    .target             = ds_target,
    .send               = ds_send,
    .cancelled          = ds_cancelled,
    .dnd_drop_performed = ds_dnd_drop_performed,
    .dnd_finished       = ds_dnd_finished,
    .action             = ds_action,
};

static void dd_data_offer(void *data, struct wl_data_device *dd, struct wl_data_offer *offer) {
    (void)data;
    (void)dd;
    if (offer) {
        wl_data_offer_destroy(offer);
    }
}

static void dd_enter(void *data, struct wl_data_device *dd, uint32_t serial,
                     struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y,
                     struct wl_data_offer *offer) {
    (void)data; (void)dd; (void)serial; (void)surface; (void)x; (void)y; (void)offer;
}

static void dd_leave(void *data, struct wl_data_device *dd) {
    (void)data; (void)dd;
}

static void dd_motion(void *data, struct wl_data_device *dd, uint32_t time,
                      wl_fixed_t x, wl_fixed_t y) {
    (void)data; (void)dd; (void)time; (void)x; (void)y;
}

static void dd_drop(void *data, struct wl_data_device *dd) {
    (void)data; (void)dd;
}

static void dd_selection(void *data, struct wl_data_device *dd, struct wl_data_offer *offer) {
    (void)data; (void)dd; (void)offer;
}

const struct wl_data_device_listener tr_dnd_dd_listener = {
    .data_offer = dd_data_offer,
    .enter      = dd_enter,
    .leave      = dd_leave,
    .motion     = dd_motion,
    .drop       = dd_drop,
    .selection  = dd_selection,
};

static void ptr_enter(void *data, struct wl_pointer *ptr, uint32_t serial,
                      struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    (void)ptr; (void)serial; (void)surface; (void)sx; (void)sy;
    ctx->entered = true;
}

static void ptr_leave(void *data, struct wl_pointer *ptr, uint32_t serial,
                      struct wl_surface *surface) {
    (void)data; (void)ptr; (void)serial; (void)surface;
}

static void ptr_motion(void *data, struct wl_pointer *ptr, uint32_t time,
                       wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)ptr; (void)time; (void)sx; (void)sy;
}

static void ptr_button(void *data, struct wl_pointer *ptr, uint32_t serial,
                       uint32_t time, uint32_t button, uint32_t state) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    (void)ptr;
    (void)time;
    if (button == TR_DND_BTN_LEFT &&
        state == WL_POINTER_BUTTON_STATE_PRESSED &&
        !ctx->drag_started) {
        ctx->drag_started = true;
        ctx->data_source = wl_data_device_manager_create_data_source(ctx->ddm);
        if (!ctx->data_source) {
            ctx->done = true;
            return;
        }
        wl_data_source_add_listener(ctx->data_source, &g_ds_listener, ctx);
        wl_data_source_offer(ctx->data_source, "text/uri-list");
        wl_data_source_set_actions(ctx->data_source,
            WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |
            WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
        wl_data_device_start_drag(ctx->data_device, ctx->data_source,
                                  ctx->surface, NULL, serial);

        struct wl_region *empty = wl_compositor_create_region(ctx->compositor);
        if (empty) {
            wl_surface_set_input_region(ctx->surface, empty);
            wl_region_destroy(empty);
        }
        wl_surface_commit(ctx->surface);
        wl_display_flush(ctx->display);
    }
}

static void ptr_axis(void *data, struct wl_pointer *ptr, uint32_t time,
                     uint32_t axis, wl_fixed_t val) {
    (void)data; (void)ptr; (void)time; (void)axis; (void)val;
}
static void ptr_frame(void *data, struct wl_pointer *ptr) { (void)data; (void)ptr; }
static void ptr_axis_source(void *data, struct wl_pointer *ptr, uint32_t s) { (void)data; (void)ptr; (void)s; }
static void ptr_axis_stop(void *data, struct wl_pointer *ptr, uint32_t t, uint32_t a) { (void)data; (void)ptr; (void)t; (void)a; }
static void ptr_axis_discrete(void *data, struct wl_pointer *ptr, uint32_t a, int32_t d) { (void)data; (void)ptr; (void)a; (void)d; }

static const struct wl_pointer_listener g_ptr_listener = {
    .enter         = ptr_enter,
    .leave         = ptr_leave,
    .motion        = ptr_motion,
    .button        = ptr_button,
    .axis          = ptr_axis,
    .frame         = ptr_frame,
    .axis_source   = ptr_axis_source,
    .axis_stop     = ptr_axis_stop,
    .axis_discrete = ptr_axis_discrete,
};

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ctx->pointer) {
        ctx->pointer = wl_seat_get_pointer(seat);
        if (ctx->pointer) {
            wl_pointer_add_listener(ctx->pointer, &g_ptr_listener, ctx);
        }
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener g_seat_listener = {
    .capabilities = seat_caps,
    .name         = seat_name,
};

static void out_geometry(void *data, struct wl_output *output, int32_t x, int32_t y,
                         int32_t pw, int32_t ph, int32_t subpixel,
                         const char *make, const char *model, int32_t transform) {
    dnd_output_t *o = (dnd_output_t *)data;
    (void)output; (void)x; (void)y; (void)pw; (void)ph;
    (void)subpixel; (void)make; (void)model;
    o->transform = transform;
}

static void out_mode(void *data, struct wl_output *output, uint32_t flags,
                     int32_t w, int32_t h, int32_t refresh) {
    dnd_output_t *o = (dnd_output_t *)data;
    (void)output; (void)refresh;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        o->mode_w = w;
        o->mode_h = h;
    }
}

static void out_done(void *data, struct wl_output *output) { (void)data; (void)output; }

static void out_scale(void *data, struct wl_output *output, int32_t factor) {
    dnd_output_t *o = (dnd_output_t *)data;
    (void)output;
    if (factor > 0) o->scale = factor;
}

#ifdef WL_OUTPUT_NAME_SINCE_VERSION
static void out_name(void *data, struct wl_output *output, const char *name) {
    dnd_output_t *o = (dnd_output_t *)data;
    (void)output;
    if (name) snprintf(o->name, sizeof(o->name), "%s", name);
}

static void out_description(void *data, struct wl_output *output, const char *desc) {
    (void)data; (void)output; (void)desc;
}
#endif

static const struct wl_output_listener g_out_listener = {
    .geometry    = out_geometry,
    .mode        = out_mode,
    .done        = out_done,
    .scale       = out_scale,
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
    .name        = out_name,
    .description = out_description,
#endif
};

static void ls_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                         uint32_t serial, uint32_t w, uint32_t h) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    wl_surface_attach(ctx->surface, ctx->buffer, 0, 0);
    wl_surface_damage_buffer(ctx->surface, 0, 0, TR_DND_OVERLAY_SIZE, TR_DND_OVERLAY_SIZE);
    wl_surface_commit(ctx->surface);
    ctx->configured = true;
}

static void ls_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    (void)ls;
    ctx->done = true;
}

const struct zwlr_layer_surface_v1_listener tr_dnd_ls_listener = {
    .configure = ls_configure,
    .closed    = ls_closed,
};

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t ver) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        ctx->compositor = (struct wl_compositor *)wl_registry_bind(
            reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        ctx->shm = (struct wl_shm *)wl_registry_bind(
            reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        ctx->seat = (struct wl_seat *)wl_registry_bind(
            reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
        if (ctx->seat) {
            wl_seat_add_listener(ctx->seat, &g_seat_listener, ctx);
        }
    } else if (strcmp(iface, wl_data_device_manager_interface.name) == 0) {
        ctx->ddm = (struct wl_data_device_manager *)wl_registry_bind(
            reg, name, &wl_data_device_manager_interface, ver < 3 ? ver : 3);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        ctx->layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(
            reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
        uint32_t bind_ver = ver < 2 ? ver : 2;
        ctx->vptr_mgr = (struct zwlr_virtual_pointer_manager_v1 *)wl_registry_bind(
            reg, name, &zwlr_virtual_pointer_manager_v1_interface, bind_ver);
        ctx->vptr_mgr_ver = bind_ver;
    } else if (strcmp(iface, wl_output_interface.name) == 0 &&
               ctx->output_count < TR_DND_MAX_OUTPUTS) {
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
        uint32_t max_ver = 4;
#else
        uint32_t max_ver = 3;
#endif
        uint32_t bind_ver = ver < max_ver ? ver : max_ver;
        dnd_output_t *o = &ctx->outputs[ctx->output_count];
        memset(o, 0, sizeof(*o));
        o->scale = 1;
        o->global_name = name;
        o->output = (struct wl_output *)wl_registry_bind(
            reg, name, &wl_output_interface, bind_ver);
        if (o->output) {
            wl_output_add_listener(o->output, &g_out_listener, o);
            ctx->output_count++;
        }
    }
}

static void reg_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

const struct wl_registry_listener tr_dnd_reg_listener = {
    .global        = reg_global,
    .global_remove = reg_global_remove,
};

