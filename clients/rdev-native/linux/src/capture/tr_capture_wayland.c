#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_internal.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "linux-dmabuf-unstable-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

static struct wl_output *select_target_output(tr_capture_t *cap);
static void try_rebind_target_output(tr_capture_t *cap);

static uint32_t wl_shm_to_drm_format(uint32_t wl_fmt) {
    switch (wl_fmt) {
        case WL_SHM_FORMAT_ARGB8888:
            return TR_DRM_FORMAT_ARGB8888;
        case WL_SHM_FORMAT_XRGB8888:
            return TR_DRM_FORMAT_XRGB8888;
        case WL_SHM_FORMAT_ABGR8888:
            return TR_DRM_FORMAT_ABGR8888;
        case WL_SHM_FORMAT_XBGR8888:
            return TR_DRM_FORMAT_XBGR8888;
        default:
            return wl_fmt;
    }
}

static void shm_buf_destroy(shm_buf_t *b) {
    if (b->wl_buf) {
        wl_buffer_destroy(b->wl_buf);
        b->wl_buf = NULL;
    }
    if (b->data && b->data != MAP_FAILED) {
        munmap(b->data, b->size);
        b->data = NULL;
    }
    if (b->fd >= 0) {
        close(b->fd);
        b->fd = -1;
    }
    b->size       = 0;
    b->width      = 0;
    b->height     = 0;
    b->stride     = 0;
    b->wl_format  = 0;
    b->drm_format = 0;
}

static int shm_buf_ensure(struct wl_shm *shm, shm_buf_t *b,
                          uint32_t w, uint32_t h, uint32_t stride, uint32_t wl_fmt) {
    if (b->wl_buf && b->width == w && b->height == h &&
        b->stride == stride && b->wl_format == wl_fmt) {
        return 0;
    }

    shm_buf_destroy(b);

    size_t size = (size_t)stride * (size_t)h;
    if (size == 0) {
        return -1;
    }

    int fd = memfd_create("tailremote-shm", MFD_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return -1;
    }

    uint8_t *data = (uint8_t *)mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return -1;
    }

    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    if (!pool) {
        munmap(data, size);
        close(fd);
        return -1;
    }

    struct wl_buffer *wl_buf = wl_shm_pool_create_buffer(
        pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, wl_fmt);
    wl_shm_pool_destroy(pool);

    if (!wl_buf) {
        munmap(data, size);
        close(fd);
        return -1;
    }

    b->fd         = fd;
    b->data       = data;
    b->size       = size;
    b->width      = w;
    b->height     = h;
    b->stride     = stride;
    b->wl_format  = wl_fmt;
    b->drm_format = wl_shm_to_drm_format(wl_fmt);
    b->wl_buf     = wl_buf;
    return 0;
}

/* wl_output listener (v4 provides output name directly) */
static void output_handle_geometry(void *data, struct wl_output *o, int32_t x, int32_t y,
                                   int32_t pw, int32_t ph, int32_t subpixel,
                                   const char *make, const char *model, int32_t transform) {
    (void)data; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)subpixel; (void)make; (void)model; (void)transform;
}
static void output_handle_mode(void *data, struct wl_output *o, uint32_t flags,
                               int32_t w, int32_t h, int32_t refresh) {
    (void)o; (void)w; (void)h;
    wl_output_entry_t *entry = (wl_output_entry_t *)data;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && refresh > 0) {
        entry->refresh_hz = (refresh + 500) / 1000;
        if (entry->cap && entry->output == entry->cap->target_output) {
            entry->cap->monitor_hz = entry->refresh_hz;
        }
    }
}
static void output_handle_done(void *data, struct wl_output *o) {
    (void)o;
    wl_output_entry_t *entry = (wl_output_entry_t *)data;
    if (!entry || !entry->cap) {
        return;
    }
    if (entry->name[0] == '\0' && !entry->cap->xdg_output_mgr) {
        snprintf(entry->name, sizeof(entry->name), "wl_output-%u", entry->global_name);
    }
    if (entry->name[0] != '\0') {
        try_rebind_target_output(entry->cap);
    }
}
static void output_handle_scale(void *data, struct wl_output *o, int32_t factor) {
    (void)data; (void)o; (void)factor;
}
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
static void output_handle_name(void *data, struct wl_output *o, const char *name) {
    (void)o;
    wl_output_entry_t *entry = (wl_output_entry_t *)data;
    if (name) {
        snprintf(entry->name, sizeof(entry->name), "%s", name);
    }
}
static void output_handle_description(void *data, struct wl_output *o, const char *desc) {
    (void)data; (void)o; (void)desc;
}
#endif

static const struct wl_output_listener k_output_listener = {
    .geometry    = output_handle_geometry,
    .mode        = output_handle_mode,
    .done        = output_handle_done,
    .scale       = output_handle_scale,
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
    .name        = output_handle_name,
    .description = output_handle_description,
#endif
};

static void xdg_output_handle_logical_position(void *data, struct zxdg_output_v1 *xo,
                                               int32_t x, int32_t y) {
    (void)data; (void)xo; (void)x; (void)y;
}
static void xdg_output_handle_logical_size(void *data, struct zxdg_output_v1 *xo,
                                           int32_t w, int32_t h) {
    (void)data; (void)xo; (void)w; (void)h;
}
static void xdg_output_handle_done(void *data, struct zxdg_output_v1 *xo) {
    (void)xo;
    wl_output_entry_t *entry = (wl_output_entry_t *)data;
    if (!entry || !entry->cap) {
        return;
    }
    if (entry->name[0] == '\0') {
        snprintf(entry->name, sizeof(entry->name), "wl_output-%u", entry->global_name);
    }
    try_rebind_target_output(entry->cap);
}
static void xdg_output_handle_name(void *data, struct zxdg_output_v1 *xo, const char *name) {
    (void)xo;
    wl_output_entry_t *entry = (wl_output_entry_t *)data;
    if (name && name[0] && entry->name[0] == '\0') {
        snprintf(entry->name, sizeof(entry->name), "%s", name);
    }
}
static void xdg_output_handle_description(void *data, struct zxdg_output_v1 *xo, const char *desc) {
    (void)data; (void)xo; (void)desc;
}

static const struct zxdg_output_v1_listener k_xdg_output_listener = {
    .logical_position = xdg_output_handle_logical_position,
    .logical_size     = xdg_output_handle_logical_size,
    .done             = xdg_output_handle_done,
    .name             = xdg_output_handle_name,
    .description      = xdg_output_handle_description,
};

#ifdef ZWP_LINUX_DMABUF_V1_GET_DEFAULT_FEEDBACK_SINCE_VERSION
static void dmabuf_feedback_done(void *data, struct zwp_linux_dmabuf_feedback_v1 *fb) {
    (void)data; (void)fb;
}

static void dmabuf_feedback_format_table(void *data, struct zwp_linux_dmabuf_feedback_v1 *fb,
                                         int32_t fd, uint32_t size) {
    (void)fb;
    tr_capture_dmabuf_set_format_table((tr_capture_t *)data, fd, size);
}

static void dmabuf_feedback_main_device(void *data, struct zwp_linux_dmabuf_feedback_v1 *fb,
                                        struct wl_array *device) {
    (void)fb;
    tr_capture_t *cap = (tr_capture_t *)data;
    if (cap && device && device->size == sizeof(dev_t)) {
        memcpy(&cap->dmabuf_main_device, device->data, sizeof(dev_t));
        cap->has_dmabuf_main_device = true;
    }
}

static void dmabuf_feedback_tranche_done(void *data, struct zwp_linux_dmabuf_feedback_v1 *fb) {
    (void)data; (void)fb;
}

static void dmabuf_feedback_tranche_target_device(void *data,
                                                  struct zwp_linux_dmabuf_feedback_v1 *fb,
                                                  struct wl_array *device) {
    (void)data; (void)fb; (void)device;
}

static void dmabuf_feedback_tranche_formats(void *data,
                                            struct zwp_linux_dmabuf_feedback_v1 *fb,
                                            struct wl_array *indices) {
    (void)fb;
    tr_capture_t *cap = (tr_capture_t *)data;
    if (cap && indices && indices->data && indices->size >= sizeof(uint16_t)) {
        tr_capture_dmabuf_add_tranche_formats(
            cap, (const uint16_t *)indices->data, indices->size / sizeof(uint16_t));
    }
}

static void dmabuf_feedback_tranche_flags(void *data,
                                          struct zwp_linux_dmabuf_feedback_v1 *fb,
                                          uint32_t flags) {
    (void)data; (void)fb; (void)flags;
}

static const struct zwp_linux_dmabuf_feedback_v1_listener k_dmabuf_feedback_listener = {
    .done                  = dmabuf_feedback_done,
    .format_table          = dmabuf_feedback_format_table,
    .main_device           = dmabuf_feedback_main_device,
    .tranche_done          = dmabuf_feedback_tranche_done,
    .tranche_target_device = dmabuf_feedback_tranche_target_device,
    .tranche_formats       = dmabuf_feedback_tranche_formats,
    .tranche_flags         = dmabuf_feedback_tranche_flags,
};
#endif

/* wl_registry listener */
static void registry_handle_global(void *data, struct wl_registry *reg,
                                   uint32_t name, const char *iface, uint32_t version) {
    tr_capture_t *cap = (tr_capture_t *)data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        uint32_t bind_ver = version < 4 ? version : 4;
        cap->compositor = (struct wl_compositor *)
            wl_registry_bind(reg, name, &wl_compositor_interface, bind_ver);
    } else if (strcmp(iface, zwp_idle_inhibit_manager_v1_interface.name) == 0) {
        cap->idle_inhibit_mgr = (struct zwp_idle_inhibit_manager_v1 *)
            wl_registry_bind(reg, name, &zwp_idle_inhibit_manager_v1_interface, 1);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        cap->shm = (struct wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, zwp_linux_dmabuf_v1_interface.name) == 0) {
#ifdef ZWP_LINUX_DMABUF_V1_GET_DEFAULT_FEEDBACK_SINCE_VERSION
        uint32_t max_ver = 4;
#else
        uint32_t max_ver = 3;
#endif
        uint32_t bind_ver = version < max_ver ? version : max_ver;
        cap->linux_dmabuf = (struct zwp_linux_dmabuf_v1 *)
            wl_registry_bind(reg, name, &zwp_linux_dmabuf_v1_interface, bind_ver);
        cap->dmabuf_ver = bind_ver;
    } else if (strcmp(iface, zwlr_screencopy_manager_v1_interface.name) == 0) {
        uint32_t bind_ver = version < 3 ? version : 3;
        cap->screencopy_mgr = (struct zwlr_screencopy_manager_v1 *)
            wl_registry_bind(reg, name, &zwlr_screencopy_manager_v1_interface, bind_ver);
        cap->screencopy_ver = bind_ver;
    } else if (strcmp(iface, zxdg_output_manager_v1_interface.name) == 0 && !cap->xdg_output_mgr) {
        uint32_t bind_ver = version < 3u ? version : 3u;
        cap->xdg_output_mgr = (struct zxdg_output_manager_v1 *)
            wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, bind_ver);
    } else if (strcmp(iface, wl_output_interface.name) == 0) {
        wl_output_entry_t *e = NULL;
        for (int i = 0; i < TR_MAX_OUTPUTS; i++) {
            if (!cap->outputs[i].output) {
                e = &cap->outputs[i];
                break;
            }
        }
        if (e) {
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
            uint32_t max_ver = 4;
#else
            uint32_t max_ver = 3;
#endif
            uint32_t bind_ver = version < max_ver ? version : max_ver;
            memset(e, 0, sizeof(*e));
            e->cap = cap;
            e->global_name = name;
            e->version = bind_ver;
            e->output = (struct wl_output *)
                wl_registry_bind(reg, name, &wl_output_interface, bind_ver);
            if (e->output) {
                wl_output_add_listener(e->output, &k_output_listener, e);
                cap->output_count++;
                if (cap->xdg_output_mgr) {
                    e->xdg_output = zxdg_output_manager_v1_get_xdg_output(
                        cap->xdg_output_mgr, e->output);
                    if (e->xdg_output) {
                        zxdg_output_v1_add_listener(e->xdg_output, &k_xdg_output_listener, e);
                    }
                }
            }
        }
    }
}

static void registry_handle_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)reg;
    tr_capture_t *cap = (tr_capture_t *)data;
    if (!cap) {
        return;
    }
    for (int i = 0; i < TR_MAX_OUTPUTS; i++) {
        wl_output_entry_t *e = &cap->outputs[i];
        if (!e->output || e->global_name != name) {
            continue;
        }
        bool was_target = (e->output == cap->target_output);
        if (e->xdg_output) {
            zxdg_output_v1_destroy(e->xdg_output);
            e->xdg_output = NULL;
        }
        if (e->version >= 3u) {
            wl_output_release(e->output);
        } else {
            wl_output_destroy(e->output);
        }
        memset(e, 0, sizeof(*e));
        if (cap->output_count > 0) {
            cap->output_count--;
        }
        if (was_target) {
            cap->target_output = NULL;
            cap->monitor_hz = 0;
            if (cap->active_frame) {
                zwlr_screencopy_frame_v1_destroy(cap->active_frame);
                cap->active_frame = NULL;
            }
            cap->frame_done = false;
            cap->frame_failed = false;
            cap->use_damage_next = false;
            try_rebind_target_output(cap);
        }
        break;
    }
}

static const struct wl_registry_listener k_registry_listener = {
    .global        = registry_handle_global,
    .global_remove = registry_handle_global_remove,
};

/* zwlr_screencopy_frame_v1 listener */
static void submit_frame_copy(tr_capture_t *cap) {
    if (!cap->active_frame) {
        return;
    }

    if (!atomic_load(&cap->dmabuf_disabled) &&
        cap->linux_dmabuf && cap->dmabuf_ver >= 1 &&
        cap->gbm_dev && cap->got_dmabuf_info) {
        dmabuf_buf_t *db = &cap->dmabufs[cap->capture_idx];
        if (tr_capture_dmabuf_ensure(cap, db, cap->dmabuf_w, cap->dmabuf_h, cap->dmabuf_fmt) == 0) {
            cap->active_is_dmabuf = true;
            if (cap->use_damage_next && cap->screencopy_ver >= 2) {
                zwlr_screencopy_frame_v1_copy_with_damage(cap->active_frame, db->wl_buf);
            } else {
                zwlr_screencopy_frame_v1_copy(cap->active_frame, db->wl_buf);
            }
            return;
        }
    }

    if (!cap->got_shm_info || !cap->shm) {
        zwlr_screencopy_frame_v1_destroy(cap->active_frame);
        cap->active_frame = NULL;
        cap->frame_failed = true;
        return;
    }

    cap->active_is_dmabuf = false;
    shm_buf_t *buf = &cap->bufs[cap->capture_idx];
    if (shm_buf_ensure(cap->shm, buf, cap->shm_w, cap->shm_h,
                       cap->shm_stride, cap->shm_fmt) != 0) {
        zwlr_screencopy_frame_v1_destroy(cap->active_frame);
        cap->active_frame = NULL;
        cap->frame_failed = true;
        return;
    }

    if (cap->use_damage_next && cap->screencopy_ver >= 2) {
        zwlr_screencopy_frame_v1_copy_with_damage(cap->active_frame, buf->wl_buf);
    } else {
        zwlr_screencopy_frame_v1_copy(cap->active_frame, buf->wl_buf);
    }
}

static void frame_handle_buffer(void *data, struct zwlr_screencopy_frame_v1 *frame,
                                uint32_t format, uint32_t width, uint32_t height, uint32_t stride) {
    (void)frame;
    tr_capture_t *cap = (tr_capture_t *)data;
    cap->got_shm_info = true;
    cap->shm_fmt      = format;
    cap->shm_w        = width;
    cap->shm_h        = height;
    cap->shm_stride   = stride;

    if (cap->screencopy_ver < 3) {
        submit_frame_copy(cap);
    }
}

static void frame_handle_flags(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t flags) {
    (void)frame;
    tr_capture_t *cap = (tr_capture_t *)data;
    cap->frame_flags = flags;
}

static void frame_handle_ready(void *data, struct zwlr_screencopy_frame_v1 *frame,
                               uint32_t tv_sec_hi, uint32_t tv_sec_lo, uint32_t tv_nsec) {
    (void)tv_sec_hi; (void)tv_sec_lo; (void)tv_nsec;
    tr_capture_t *cap = (tr_capture_t *)data;
    if (cap->active_frame == frame) {
        zwlr_screencopy_frame_v1_destroy(cap->active_frame);
        cap->active_frame = NULL;
    }
    cap->frame_done = true;
}

static void frame_handle_failed(void *data, struct zwlr_screencopy_frame_v1 *frame) {
    tr_capture_t *cap = (tr_capture_t *)data;
    if (cap->active_frame == frame) {
        zwlr_screencopy_frame_v1_destroy(cap->active_frame);
        cap->active_frame = NULL;
    }
    cap->frame_failed = true;
}

static void frame_handle_damage(void *data, struct zwlr_screencopy_frame_v1 *frame,
                                uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    (void)data; (void)frame; (void)x; (void)y; (void)w; (void)h;
}

static void frame_handle_linux_dmabuf(void *data, struct zwlr_screencopy_frame_v1 *frame,
                                      uint32_t format, uint32_t width, uint32_t height) {
    (void)frame;
    tr_capture_t *cap = (tr_capture_t *)data;
    if (!cap->got_dmabuf_info && tr_capture_is_supported_dmabuf_format(format)) {
        cap->got_dmabuf_info = true;
        cap->dmabuf_fmt      = format;
        cap->dmabuf_w        = width;
        cap->dmabuf_h        = height;
    }
}

static void frame_handle_buffer_done(void *data, struct zwlr_screencopy_frame_v1 *frame) {
    (void)frame;
    tr_capture_t *cap = (tr_capture_t *)data;
    submit_frame_copy(cap);
}

static const struct zwlr_screencopy_frame_v1_listener k_frame_listener = {
    .buffer       = frame_handle_buffer,
    .flags        = frame_handle_flags,
    .ready        = frame_handle_ready,
    .failed       = frame_handle_failed,
    .damage       = frame_handle_damage,
    .linux_dmabuf = frame_handle_linux_dmabuf,
    .buffer_done  = frame_handle_buffer_done,
};

void tr_capture_start_frame(tr_capture_t *cap) {
    if (cap->active_frame || !cap->screencopy_mgr || !cap->target_output) {
        return;
    }
    cap->got_shm_info     = false;
    cap->got_dmabuf_info  = false;
    cap->active_is_dmabuf = false;
    cap->frame_flags      = 0;
    cap->frame_done       = false;
    cap->frame_failed     = false;

    cap->active_frame = zwlr_screencopy_manager_v1_capture_output(
        cap->screencopy_mgr, atomic_load(&cap->show_cursor) ? 1 : 0, cap->target_output);
    if (cap->active_frame) {
        zwlr_screencopy_frame_v1_add_listener(cap->active_frame, &k_frame_listener, cap);
    }
}

static struct wl_output *select_target_output(tr_capture_t *cap) {
    if (cap->output_count <= 0) {
        return NULL;
    }

    char want[64] = {0};
    char primary[64] = {0};
    if (cap->display_id[0] != '\0') {
        snprintf(want, sizeof(want), "%s", cap->display_id);
    } else if (cap->target_output_name[0] != '\0') {
        snprintf(want, sizeof(want), "%s", cap->target_output_name);
    }

    tr_display_t list[TR_MAX_OUTPUTS];
    int n = tr_capture_list_displays(list, TR_MAX_OUTPUTS);
    for (int i = 0; i < n; i++) {
        if (list[i].primary) {
            snprintf(primary, sizeof(primary), "%s", list[i].id);
            break;
        }
    }
    if (want[0] == '\0' && primary[0] != '\0') {
        snprintf(want, sizeof(want), "%s", primary);
    }

    wl_output_entry_t *chosen = NULL;
    wl_output_entry_t *primary_entry = NULL;
    wl_output_entry_t *first_entry = NULL;
    for (int i = 0; i < TR_MAX_OUTPUTS; i++) {
        wl_output_entry_t *e = &cap->outputs[i];
        if (!e->output) {
            continue;
        }
        if (!first_entry) {
            first_entry = e;
        }
        if (want[0] != '\0' && strcmp(e->name, want) == 0) {
            chosen = e;
            break;
        }
        if (!primary_entry && primary[0] != '\0' && strcmp(e->name, primary) == 0) {
            primary_entry = e;
        }
    }

    if (!chosen) {
        chosen = primary_entry ? primary_entry : first_entry;
    }
    if (!chosen) {
        return NULL;
    }

    if (chosen->name[0] != '\0') {
        snprintf(cap->target_output_name, sizeof(cap->target_output_name), "%s", chosen->name);
    }
    cap->monitor_hz = chosen->refresh_hz;
    atomic_store(&cap->is_headless, is_headless_display_id(chosen->name));
    return chosen->output;
}

static void try_rebind_target_output(tr_capture_t *cap) {
    if (!cap || !cap->wayland_initialized || cap->target_output != NULL || cap->output_count <= 0) {
        return;
    }
    cap->target_output = select_target_output(cap);
    if (cap->target_output) {
        cap->use_damage_next = false;
        tr_capture_sync_cursor_hide(cap);
        tr_capture_start_frame(cap);
    }
}

void tr_capture_close_wayland(tr_capture_t *cap) {
    cap->wayland_initialized = false;
    if (cap->active_frame) {
        zwlr_screencopy_frame_v1_destroy(cap->active_frame);
        cap->active_frame = NULL;
    }
    for (int i = 0; i < TR_BUF_SLOTS; i++) {
        shm_buf_destroy(&cap->bufs[i]);
        free(cap->flip_bufs[i]);
        cap->flip_bufs[i] = NULL;
        cap->flip_caps[i] = 0;
    }
    tr_capture_release_dmabufs(cap);
    tr_capture_dmabuf_clear_formats(cap);
    tr_capture_gbm_destroy(cap);
    cap->has_dmabuf_main_device = false;
    cap->preferred_render_idx = 0;
    atomic_store(&cap->selected_render_idx, 0);

    for (int i = 0; i < TR_MAX_OUTPUTS; i++) {
        if (cap->outputs[i].xdg_output) {
            zxdg_output_v1_destroy(cap->outputs[i].xdg_output);
            cap->outputs[i].xdg_output = NULL;
        }
        if (cap->outputs[i].output) {
            if (cap->outputs[i].version >= 3u) {
                wl_output_release(cap->outputs[i].output);
            } else {
                wl_output_destroy(cap->outputs[i].output);
            }
            cap->outputs[i].output = NULL;
        }
        memset(&cap->outputs[i], 0, sizeof(cap->outputs[i]));
    }
    cap->output_count  = 0;
    cap->target_output = NULL;
    cap->monitor_hz    = 0;

    if (cap->xdg_output_mgr) {
        zxdg_output_manager_v1_destroy(cap->xdg_output_mgr);
        cap->xdg_output_mgr = NULL;
    }

    if (cap->idle_inhibitor) {
        zwp_idle_inhibitor_v1_destroy(cap->idle_inhibitor);
        cap->idle_inhibitor = NULL;
    }
    if (cap->idle_surface) {
        wl_surface_destroy(cap->idle_surface);
        cap->idle_surface = NULL;
    }
    if (cap->idle_inhibit_mgr) {
        zwp_idle_inhibit_manager_v1_destroy(cap->idle_inhibit_mgr);
        cap->idle_inhibit_mgr = NULL;
    }
    if (cap->compositor) {
        wl_compositor_destroy(cap->compositor);
        cap->compositor = NULL;
    }
    if (cap->screencopy_mgr) {
        zwlr_screencopy_manager_v1_destroy(cap->screencopy_mgr);
        cap->screencopy_mgr = NULL;
    }
    if (cap->linux_dmabuf) {
        zwp_linux_dmabuf_v1_destroy(cap->linux_dmabuf);
        cap->linux_dmabuf = NULL;
    }
    if (cap->shm) {
        wl_shm_destroy(cap->shm);
        cap->shm = NULL;
    }
    if (cap->registry) {
        wl_registry_destroy(cap->registry);
        cap->registry = NULL;
    }
    if (cap->dpy) {
        wl_display_disconnect(cap->dpy);
        cap->dpy = NULL;
    }
}

bool tr_capture_open_wayland(tr_capture_t *cap) {
    cap->dpy = wl_display_connect(NULL);
    if (!cap->dpy) {
        fprintf(stderr, "[capture] wl_display_connect failed\n");
        return false;
    }

    cap->has_dmabuf_main_device = false;
    cap->preferred_render_idx = 0;
    atomic_store(&cap->selected_render_idx, 0);

    cap->registry = wl_display_get_registry(cap->dpy);
    wl_registry_add_listener(cap->registry, &k_registry_listener, cap);
    wl_display_roundtrip(cap->dpy); /* globals */
    if (cap->xdg_output_mgr) {
        for (int i = 0; i < TR_MAX_OUTPUTS; i++) {
            wl_output_entry_t *e = &cap->outputs[i];
            if (!e->output || e->xdg_output) continue;
            e->xdg_output = zxdg_output_manager_v1_get_xdg_output(cap->xdg_output_mgr, e->output);
            if (e->xdg_output) {
                zxdg_output_v1_add_listener(e->xdg_output, &k_xdg_output_listener, e);
            }
        }
    }
#ifdef ZWP_LINUX_DMABUF_V1_GET_DEFAULT_FEEDBACK_SINCE_VERSION
    struct zwp_linux_dmabuf_feedback_v1 *dmabuf_fb = NULL;
    if (cap->linux_dmabuf && cap->dmabuf_ver >= 4u) {
        dmabuf_fb = zwp_linux_dmabuf_v1_get_default_feedback(cap->linux_dmabuf);
        if (dmabuf_fb) {
            zwp_linux_dmabuf_feedback_v1_add_listener(
                dmabuf_fb, &k_dmabuf_feedback_listener, cap);
        }
    }
#endif
    wl_display_roundtrip(cap->dpy); /* wl_output / zxdg_output / dmabuf feedback events */
#ifdef ZWP_LINUX_DMABUF_V1_GET_DEFAULT_FEEDBACK_SINCE_VERSION
    if (dmabuf_fb) {
        zwp_linux_dmabuf_feedback_v1_destroy(dmabuf_fb);
        dmabuf_fb = NULL;
    }
    tr_capture_dmabuf_clear_format_table(cap);
#endif
    if (cap->has_dmabuf_main_device) {
        int render_idx = 0;
        if (tr_capture_resolve_render_node_from_dev(cap->dmabuf_main_device, &render_idx)) {
            cap->preferred_render_idx = render_idx;
            atomic_store(&cap->selected_render_idx, render_idx);
        }
    }
    for (int i = 0; i < TR_MAX_OUTPUTS; i++) {
        if (cap->outputs[i].output && cap->outputs[i].name[0] == '\0') {
            snprintf(cap->outputs[i].name, sizeof(cap->outputs[i].name),
                     "wl_output-%u", cap->outputs[i].global_name);
        }
    }

    if (!cap->shm || !cap->screencopy_mgr) {
        fprintf(stderr, "[capture] compositor missing wl_shm or zwlr_screencopy_manager_v1\n");
        tr_capture_close_wayland(cap);
        return false;
    }

    cap->target_output = select_target_output(cap);
    if (!cap->target_output) {
        fprintf(stderr, "[capture] no Wayland outputs available\n");
        tr_capture_close_wayland(cap);
        return false;
    }
    cap->wayland_initialized = true;
    tr_capture_sync_cursor_hide(cap);

    if (cap->compositor && cap->idle_inhibit_mgr) {
        cap->idle_surface = wl_compositor_create_surface(cap->compositor);
        if (cap->idle_surface) {
            cap->idle_inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(
                cap->idle_inhibit_mgr, cap->idle_surface);
            wl_display_flush(cap->dpy);
        }
    }

    if (cap->linux_dmabuf && cap->dmabuf_ver >= 1 && !atomic_load(&cap->dmabuf_disabled)) {
        (void)tr_capture_gbm_init(cap);
    }
    return true;
}
