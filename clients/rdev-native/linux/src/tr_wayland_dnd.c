#include "tr_wayland_dnd_internal.h"
#include "util/tr_hypr.h"
static pthread_mutex_t g_dnd_mu = PTHREAD_MUTEX_INITIALIZER;

uint64_t tr_dnd_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

/* ---------- Hyprland Monitor Geometry Helper ---------- */

typedef struct {
    char name[64];
    int logical_w;
    int logical_h;
} hypr_mon_geom_t;

static bool query_hypr_monitor(const char *display_id, hypr_mon_geom_t *out) {
    tr_jv_t *root = tr_hypr_ctl_json("monitors", TR_DND_HYPR_TIMEOUT_MS, TR_DND_HYPR_MAX_JSON);
    if (!tr_jv_is_arr(root)) {
        tr_json_free(root);
        return false;
    }

    const tr_jv_t *first = NULL;
    const tr_jv_t *focused = NULL;
    const tr_jv_t *matched = NULL;

    size_t n = tr_jv_len(root);
    for (size_t i = 0; i < n; ++i) {
        const tr_jv_t *m = tr_jv_at(root, i);
        if (!tr_jv_is_obj(m)) continue;
        if (!first) first = m;
        if (!focused && tr_jv_bool(tr_jv_get(m, "focused"), false)) {
            focused = m;
        }
        if (display_id && display_id[0]) {
            const char *mname = tr_jv_str(tr_jv_get(m, "name"), "");
            int64_t mid = tr_jv_i64(tr_jv_get(m, "id"), -1);
            char id_str[32];
            snprintf(id_str, sizeof(id_str), "%lld", (long long)mid);
            if (strcmp(mname, display_id) == 0 || strcmp(id_str, display_id) == 0) {
                matched = m;
                break;
            }
        }
    }

    const tr_jv_t *pick = matched ? matched : (focused ? focused : first);
    if (!pick) {
        tr_json_free(root);
        return false;
    }

    const char *name = tr_jv_str(tr_jv_get(pick, "name"), "");
    int w = (int)tr_jv_i64(tr_jv_get(pick, "width"), 0);
    int h = (int)tr_jv_i64(tr_jv_get(pick, "height"), 0);
    double scale = tr_jv_num(tr_jv_get(pick, "scale"), 1.0);
    int transform = (int)tr_jv_i64(tr_jv_get(pick, "transform"), 0);
    if (scale <= 0.05) scale = 1.0;

    bool rotated = (transform & 1) != 0;
    int lw = (int)llround((double)(rotated ? h : w) / scale);
    int lh = (int)llround((double)(rotated ? w : h) / scale);
    snprintf(out->name, sizeof(out->name), "%s", name);
    out->logical_w = lw;
    out->logical_h = lh;

    tr_json_free(root);
    return lw > 0 && lh > 0;
}

/* ---------- Wayland Listeners ---------- */

static struct wl_buffer *create_transparent_shm_buffer(struct wl_shm *shm, int w, int h) {
    int stride = w * 4;
    int size = stride * h;
    int fd = memfd_create("tailremote-dnd", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, size) != 0) {
        close(fd);
        return NULL;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    close(fd);
    if (!pool) return NULL;
    struct wl_buffer *buf = wl_shm_pool_create_buffer(
        pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    return buf;
}

static bool dispatch_until(dnd_ctx_t *ctx, uint64_t deadline, bool *stop_flag) {
    int fd = wl_display_get_fd(ctx->display);
    for (;;) {
        if (wl_display_dispatch_pending(ctx->display) < 0) return false;
        if (ctx->done || (stop_flag && *stop_flag)) return true;
        if (wl_display_flush(ctx->display) < 0 && errno != EAGAIN) return false;

        uint64_t now = tr_dnd_monotonic_ms();
        if (now >= deadline) return true;

        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, (int)(deadline - now));
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) return true;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
        if (pfd.revents & POLLIN) {
            if (wl_display_dispatch(ctx->display) < 0) return false;
        }
    }
}

static void cleanup_interactive_resources(dnd_ctx_t *ctx, bool button_pressed) {
    if (!ctx) return;
    if (button_pressed && ctx->vptr && ctx->display) {
        zwlr_virtual_pointer_v1_button(ctx->vptr, (uint32_t)tr_dnd_monotonic_ms(),
                                       TR_DND_BTN_LEFT,
                                       WL_POINTER_BUTTON_STATE_RELEASED);
        zwlr_virtual_pointer_v1_frame(ctx->vptr);
    }
    if (ctx->layer_surface) {
        zwlr_layer_surface_v1_destroy(ctx->layer_surface);
        ctx->layer_surface = NULL;
    }
    if (ctx->surface) {
        wl_surface_destroy(ctx->surface);
        ctx->surface = NULL;
    }
    if (ctx->buffer) {
        wl_buffer_destroy(ctx->buffer);
        ctx->buffer = NULL;
    }
    if (ctx->vptr) {
        zwlr_virtual_pointer_v1_destroy(ctx->vptr);
        ctx->vptr = NULL;
    }
    if (ctx->pointer) {
        wl_pointer_destroy(ctx->pointer);
        ctx->pointer = NULL;
    }
    if (ctx->display) {
        wl_display_flush(ctx->display);
    }
}

static void cleanup_all_resources(dnd_ctx_t *ctx, bool button_pressed) {
    if (!ctx) return;
    cleanup_interactive_resources(ctx, button_pressed);
    if (ctx->data_source) wl_data_source_destroy(ctx->data_source);
    if (ctx->data_device) wl_data_device_destroy(ctx->data_device);
    if (ctx->vptr_mgr) zwlr_virtual_pointer_manager_v1_destroy(ctx->vptr_mgr);
    if (ctx->layer_shell) zwlr_layer_shell_v1_destroy(ctx->layer_shell);
    if (ctx->ddm) wl_data_device_manager_destroy(ctx->ddm);
    if (ctx->seat) wl_seat_destroy(ctx->seat);
    if (ctx->shm) wl_shm_destroy(ctx->shm);
    if (ctx->compositor) wl_compositor_destroy(ctx->compositor);
    for (size_t i = 0; i < ctx->output_count; ++i) {
        if (ctx->outputs[i].output) wl_output_destroy(ctx->outputs[i].output);
    }
    if (ctx->registry) wl_registry_destroy(ctx->registry);
    if (ctx->display) wl_display_disconnect(ctx->display);
    free(ctx->uri_list);
    free(ctx);
}

static void *dnd_pending_reaper_thread(void *arg) {
    dnd_ctx_t *ctx = (dnd_ctx_t *)arg;
    dispatch_until(ctx, tr_dnd_monotonic_ms() + TR_DND_PENDING_REAPER_MS, NULL);
    cleanup_all_resources(ctx, false);
    return NULL;
}

tr_wl_dnd_result_t tr_wayland_dnd_drop(double norm_x, double norm_y,
                                       const char *display_id,
                                       const char *uri_list, size_t uri_len) {
    if (!uri_list || uri_len == 0) {
        return TR_WL_DND_UNAVAILABLE;
    }
    if (!isfinite(norm_x)) norm_x = 0.5;
    if (!isfinite(norm_y)) norm_y = 0.5;
    if (norm_x < 0.0) norm_x = 0.0;
    if (norm_x > 1.0) norm_x = 1.0;
    if (norm_y < 0.0) norm_y = 0.0;
    if (norm_y > 1.0) norm_y = 1.0;

    dnd_ctx_t *ctx = (dnd_ctx_t *)calloc(1, sizeof(*ctx));
    if (!ctx) {
        return TR_WL_DND_UNAVAILABLE;
    }
    ctx->uri_list = (char *)malloc(uri_len);
    if (!ctx->uri_list) {
        free(ctx);
        return TR_WL_DND_UNAVAILABLE;
    }
    memcpy(ctx->uri_list, uri_list, uri_len);
    ctx->uri_len = uri_len;

    pthread_mutex_lock(&g_dnd_mu);

    const uint64_t total_deadline = tr_dnd_monotonic_ms() + TR_DND_TOTAL_TIMEOUT_MS;
    bool button_pressed = false;
    tr_wl_dnd_result_t result = TR_WL_DND_UNAVAILABLE;

    ctx->display = wl_display_connect(NULL);
    if (!ctx->display) {
        goto done;
    }
    ctx->registry = wl_display_get_registry(ctx->display);
    if (!ctx->registry) {
        goto done;
    }
    wl_registry_add_listener(ctx->registry, &tr_dnd_reg_listener, ctx);
    if (wl_display_roundtrip(ctx->display) < 0 ||
        wl_display_roundtrip(ctx->display) < 0) {
        goto done;
    }

    if (!ctx->compositor || !ctx->shm || !ctx->seat || !ctx->ddm ||
        !ctx->layer_shell || !ctx->vptr_mgr || !ctx->pointer) {
        goto done;
    }

    /* Resolve target monitor logical size and matching wl_output */
    struct wl_output *target_output = NULL;
    int logical_w = 0;
    int logical_h = 0;

    hypr_mon_geom_t hmon;
    memset(&hmon, 0, sizeof(hmon));
    if (query_hypr_monitor(display_id, &hmon)) {
        logical_w = hmon.logical_w;
        logical_h = hmon.logical_h;
        for (size_t i = 0; i < ctx->output_count; ++i) {
            if (hmon.name[0] && strcmp(ctx->outputs[i].name, hmon.name) == 0) {
                target_output = ctx->outputs[i].output;
                break;
            }
        }
    }

    if (!target_output && ctx->output_count > 0) {
        size_t pick = 0;
        if (display_id && display_id[0]) {
            for (size_t i = 0; i < ctx->output_count; ++i) {
                if (strcmp(ctx->outputs[i].name, display_id) == 0) {
                    pick = i;
                    break;
                }
            }
        }
        target_output = ctx->outputs[pick].output;
        if (logical_w <= 0 || logical_h <= 0) {
            dnd_output_t *o = &ctx->outputs[pick];
            int sc = o->scale > 0 ? o->scale : 1;
            bool rot = (o->transform & 1) != 0;
            logical_w = (rot ? o->mode_h : o->mode_w) / sc;
            logical_h = (rot ? o->mode_w : o->mode_h) / sc;
        }
    }

    if (logical_w < 16 || logical_h < 16) {
        logical_w = 1920;
        logical_h = 1080;
    }

    int half = TR_DND_OVERLAY_SIZE / 2;
    int tx = (int)llround(norm_x * (double)logical_w);
    int ty = (int)llround(norm_y * (double)logical_h);
    if (tx < half) tx = half;
    if (ty < half) ty = half;
    if (tx > logical_w - half - 1) tx = logical_w - half - 1;
    if (ty > logical_h - half - 1) ty = logical_h - half - 1;

    ctx->data_device = wl_data_device_manager_get_data_device(ctx->ddm, ctx->seat);
    if (ctx->data_device) {
        wl_data_device_add_listener(ctx->data_device, &tr_dnd_dd_listener, ctx);
    }
    if (ctx->vptr_mgr_ver >= 2 && target_output) {
        ctx->vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
            ctx->vptr_mgr, ctx->seat, target_output);
    } else {
        ctx->vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
            ctx->vptr_mgr, ctx->seat);
    }
    if (!ctx->data_device || !ctx->vptr) {
        goto done;
    }

    ctx->buffer = create_transparent_shm_buffer(ctx->shm, TR_DND_OVERLAY_SIZE, TR_DND_OVERLAY_SIZE);
    ctx->surface = wl_compositor_create_surface(ctx->compositor);
    if (!ctx->buffer || !ctx->surface) {
        goto done;
    }

    ctx->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        ctx->layer_shell, ctx->surface, target_output,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "tailremote-dnd");
    if (!ctx->layer_surface) {
        goto done;
    }
    zwlr_layer_surface_v1_add_listener(ctx->layer_surface, &tr_dnd_ls_listener, ctx);
    zwlr_layer_surface_v1_set_size(ctx->layer_surface, TR_DND_OVERLAY_SIZE, TR_DND_OVERLAY_SIZE);
    zwlr_layer_surface_v1_set_anchor(ctx->layer_surface,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_exclusive_zone(ctx->layer_surface, -1);
    zwlr_layer_surface_v1_set_margin(ctx->layer_surface, ty - half, 0, 0, tx - half);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        ctx->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    wl_surface_commit(ctx->surface);
    wl_display_flush(ctx->display);

    uint64_t cfg_deadline = tr_dnd_monotonic_ms() + TR_DND_CONFIG_TIMEOUT_MS;
    if (cfg_deadline > total_deadline) cfg_deadline = total_deadline;
    if (!dispatch_until(ctx, cfg_deadline, &ctx->configured) || !ctx->configured) {
        goto done;
    }
    if (wl_display_roundtrip(ctx->display) < 0) {
        goto done;
    }

    /* Move pointer onto the transparent overlay surface and wait for pointer.enter */
    zwlr_virtual_pointer_v1_motion_absolute(ctx->vptr, (uint32_t)tr_dnd_monotonic_ms(),
                                            (uint32_t)tx, (uint32_t)ty,
                                            (uint32_t)logical_w, (uint32_t)logical_h);
    zwlr_virtual_pointer_v1_frame(ctx->vptr);
    wl_display_flush(ctx->display);

    uint64_t enter_deadline = tr_dnd_monotonic_ms() + TR_DND_ENTER_TIMEOUT_MS;
    if (enter_deadline > total_deadline) enter_deadline = total_deadline;
    uint64_t retry_at = tr_dnd_monotonic_ms() + 40;
    if (!dispatch_until(ctx, retry_at < enter_deadline ? retry_at : enter_deadline, &ctx->entered) ||
        !ctx->entered) {
        if (!ctx->entered && tr_dnd_monotonic_ms() < enter_deadline) {
            zwlr_virtual_pointer_v1_motion_absolute(ctx->vptr, (uint32_t)tr_dnd_monotonic_ms(),
                                                    (uint32_t)(tx + 1), (uint32_t)(ty + 1),
                                                    (uint32_t)logical_w, (uint32_t)logical_h);
            zwlr_virtual_pointer_v1_frame(ctx->vptr);
            wl_display_flush(ctx->display);
            dispatch_until(ctx, enter_deadline, &ctx->entered);
        }
    }
    if (!ctx->entered) {
        goto done;
    }

    zwlr_virtual_pointer_v1_button(ctx->vptr, (uint32_t)tr_dnd_monotonic_ms(),
                                   TR_DND_BTN_LEFT,
                                   WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_frame(ctx->vptr);
    wl_display_flush(ctx->display);
    button_pressed = true;

    uint64_t press_deadline = tr_dnd_monotonic_ms() + TR_DND_PRESS_TIMEOUT_MS;
    if (press_deadline > total_deadline) press_deadline = total_deadline;
    if (!dispatch_until(ctx, press_deadline, &ctx->drag_started) || !ctx->drag_started) {
        goto done;
    }

    /* First nudge: enter the target surface beneath the overlay with the active drag */
    int tx2 = (tx + 2 < logical_w) ? tx + 2 : tx - 2;
    int ty2 = (ty + 2 < logical_h) ? ty + 2 : ty - 2;
    zwlr_virtual_pointer_v1_motion_absolute(ctx->vptr, (uint32_t)tr_dnd_monotonic_ms(),
                                            (uint32_t)tx2, (uint32_t)ty2,
                                            (uint32_t)logical_w, (uint32_t)logical_h);
    zwlr_virtual_pointer_v1_frame(ctx->vptr);
    wl_display_flush(ctx->display);

    uint64_t enter_settle = tr_dnd_monotonic_ms() + 35;
    if (enter_settle > total_deadline) enter_settle = total_deadline;
    dispatch_until(ctx, enter_settle, NULL);

    /* Second move to exact (tx, ty): delivers wl_data_device.motion at exact local coords */
    zwlr_virtual_pointer_v1_motion_absolute(ctx->vptr, (uint32_t)tr_dnd_monotonic_ms(),
                                            (uint32_t)tx, (uint32_t)ty,
                                            (uint32_t)logical_w, (uint32_t)logical_h);
    zwlr_virtual_pointer_v1_frame(ctx->vptr);
    wl_display_flush(ctx->display);

    uint64_t hover_deadline = tr_dnd_monotonic_ms() + TR_DND_HOVER_SETTLE_MS;
    if (hover_deadline > total_deadline) hover_deadline = total_deadline;
    dispatch_until(ctx, hover_deadline, NULL);

    /* Release BTN_LEFT to perform the drop */
    zwlr_virtual_pointer_v1_button(ctx->vptr, (uint32_t)tr_dnd_monotonic_ms(),
                                   TR_DND_BTN_LEFT,
                                   WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(ctx->vptr);
    wl_display_flush(ctx->display);
    button_pressed = false;

    /* Wait for dnd_finished or cancelled up to total_deadline */
    dispatch_until(ctx, total_deadline, NULL);

    if (ctx->dropped && ctx->send_ok && ctx->finished && !ctx->cancelled) {
        result = TR_WL_DND_OK;
    } else if (ctx->dropped && ctx->send_ok && !ctx->cancelled) {
        result = TR_WL_DND_PENDING;
    } else {
        result = TR_WL_DND_REJECTED;
    }

done:
    if (result == TR_WL_DND_PENDING) {
        cleanup_interactive_resources(ctx, button_pressed);
        pthread_mutex_unlock(&g_dnd_mu);

        pthread_attr_t attr;
        pthread_t tid;
        bool spawned = false;
        if (pthread_attr_init(&attr) == 0) {
            (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&tid, &attr, dnd_pending_reaper_thread, ctx) == 0) {
                spawned = true;
            }
            pthread_attr_destroy(&attr);
        }
        if (!spawned) {
            dispatch_until(ctx, tr_dnd_monotonic_ms() + 2000, NULL);
            cleanup_all_resources(ctx, false);
        }
        return result;
    }

    cleanup_all_resources(ctx, button_pressed);
    pthread_mutex_unlock(&g_dnd_mu);
    return result;
}
