#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_internal.h"
#include "linux-dmabuf-unstable-v1-client-protocol.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <wayland-client.h>

#define TR_GBM_BO_USE_RENDERING (1U << 2)
#define TR_GBM_BO_USE_LINEAR    (1U << 4)

static atomic_uint_fast64_t g_next_dmabuf_id = 1;

bool tr_capture_is_supported_dmabuf_format(uint32_t fmt) {
    return fmt == TR_DRM_FORMAT_ARGB8888 || fmt == TR_DRM_FORMAT_XRGB8888 ||
           fmt == TR_DRM_FORMAT_ABGR8888 || fmt == TR_DRM_FORMAT_XBGR8888;
}

static bool drm_render_node_is_nvidia(int render_idx) {
    char sysfs_path[128];
    snprintf(sysfs_path, sizeof(sysfs_path),
             "/sys/class/drm/renderD%d/device/vendor", render_idx);
    FILE *f = fopen(sysfs_path, "r");
    if (!f) {
        return false;
    }
    char buf[32];
    bool is_nv = false;
    if (fgets(buf, sizeof(buf), f)) {
        if (strtoul(buf, NULL, 0) == 0x10deUL) {
            is_nv = true;
        }
    }
    fclose(f);
    return is_nv;
}

bool tr_capture_resolve_render_node_from_dev(dev_t dev, int *out_render_idx) {
    if (!out_render_idx) {
        return false;
    }
    char sysfs_dir[128];
    snprintf(sysfs_dir, sizeof(sysfs_dir),
             "/sys/dev/char/%u:%u/device/drm",
             (unsigned int)major(dev), (unsigned int)minor(dev));
    DIR *d = opendir(sysfs_dir);
    if (!d) {
        return false;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "renderD", 7) != 0 ||
            !isdigit((unsigned char)ent->d_name[7])) {
            continue;
        }
        char *end = NULL;
        long idx = strtol(ent->d_name + 7, &end, 10);
        if (end && *end == '\0' && idx >= 128 && idx <= 255) {
            *out_render_idx = (int)idx;
            closedir(d);
            return true;
        }
    }
    closedir(d);
    return false;
}

static bool try_open_gbm_render_node(tr_capture_t *cap, int render_idx) {
    if (render_idx < 128 || drm_render_node_is_nvidia(render_idx)) {
        return false;
    }
    char dev_path[64];
    snprintf(dev_path, sizeof(dev_path), "/dev/dri/renderD%d", render_idx);
    int fd = open(dev_path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    struct gbm_device *dev = cap->gbm.create_device(fd);
    if (!dev) {
        close(fd);
        return false;
    }

    struct gbm_bo *bo = cap->gbm.bo_create(
        dev, 64, 64, TR_DRM_FORMAT_XRGB8888,
        TR_GBM_BO_USE_RENDERING | TR_GBM_BO_USE_LINEAR);
    if (!bo) {
        cap->gbm.device_destroy(dev);
        close(fd);
        return false;
    }

    int bo_fd = cap->gbm.bo_get_fd(bo);
    if (bo_fd < 0) {
        cap->gbm.bo_destroy(bo);
        cap->gbm.device_destroy(dev);
        close(fd);
        return false;
    }

    close(bo_fd);
    cap->gbm.bo_destroy(bo);

    cap->drm_fd  = fd;
    cap->gbm_dev = dev;
    atomic_store(&cap->selected_render_idx, render_idx);
    return true;
}

bool tr_capture_gbm_init(tr_capture_t *cap) {
    memset(&cap->gbm, 0, sizeof(cap->gbm));
    cap->drm_fd = -1;
    cap->gbm_dev = NULL;

    cap->gbm.so = dlopen("libgbm.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!cap->gbm.so) {
        return false;
    }
    cap->gbm.create_device            = (pfn_gbm_create_device)dlsym(cap->gbm.so, "gbm_create_device");
    cap->gbm.device_destroy           = (pfn_gbm_device_destroy)dlsym(cap->gbm.so, "gbm_device_destroy");
    cap->gbm.bo_create                = (pfn_gbm_bo_create)dlsym(cap->gbm.so, "gbm_bo_create");
    cap->gbm.bo_create_with_modifiers = (pfn_gbm_bo_create_with_modifiers)dlsym(
        cap->gbm.so, "gbm_bo_create_with_modifiers");
    cap->gbm.bo_destroy               = (pfn_gbm_bo_destroy)dlsym(cap->gbm.so, "gbm_bo_destroy");
    cap->gbm.bo_get_fd       = (pfn_gbm_bo_get_fd)dlsym(cap->gbm.so, "gbm_bo_get_fd");
    cap->gbm.bo_get_stride   = (pfn_gbm_bo_get_stride)dlsym(cap->gbm.so, "gbm_bo_get_stride");
    cap->gbm.bo_get_offset   = (pfn_gbm_bo_get_offset)dlsym(cap->gbm.so, "gbm_bo_get_offset");
    cap->gbm.bo_get_modifier = (pfn_gbm_bo_get_modifier)dlsym(cap->gbm.so, "gbm_bo_get_modifier");

    if (!cap->gbm.create_device || !cap->gbm.device_destroy ||
        !cap->gbm.bo_create || !cap->gbm.bo_destroy ||
        !cap->gbm.bo_get_fd || !cap->gbm.bo_get_stride) {
        dlclose(cap->gbm.so);
        memset(&cap->gbm, 0, sizeof(cap->gbm));
        return false;
    }

    int preferred = cap->preferred_render_idx;
    if (preferred >= 128 && try_open_gbm_render_node(cap, preferred)) {
        return true;
    }

    for (int idx = 128; idx <= 135; idx++) {
        if (idx == preferred) {
            continue;
        }
        if (try_open_gbm_render_node(cap, idx)) {
            return true;
        }
    }

    dlclose(cap->gbm.so);
    memset(&cap->gbm, 0, sizeof(cap->gbm));
    return false;
}

void tr_capture_gbm_destroy(tr_capture_t *cap) {
    if (cap->gbm_dev && cap->gbm.device_destroy) {
        cap->gbm.device_destroy(cap->gbm_dev);
        cap->gbm_dev = NULL;
    }
    if (cap->drm_fd >= 0) {
        close(cap->drm_fd);
        cap->drm_fd = -1;
    }
    if (cap->gbm.so) {
        dlclose(cap->gbm.so);
        memset(&cap->gbm, 0, sizeof(cap->gbm));
    }
}

static void dmabuf_buf_destroy(tr_capture_t *cap, dmabuf_buf_t *b) {
    if (b->wl_buf) {
        wl_buffer_destroy(b->wl_buf);
        b->wl_buf = NULL;
    }
    if (b->fd >= 0) {
        close(b->fd);
        b->fd = -1;
    }
    if (b->bo && cap->gbm.bo_destroy) {
        cap->gbm.bo_destroy(b->bo);
        b->bo = NULL;
    }
    b->width      = 0;
    b->height     = 0;
    b->stride     = 0;
    b->offset     = 0;
    b->drm_format = 0;
    b->modifier   = 0;
    b->id         = 0;
}

typedef struct {
    struct wl_buffer *wl_buf;
    bool              done;
    bool              failed;
} dmabuf_create_state_t;

static void dmabuf_params_created(void *data, struct zwp_linux_buffer_params_v1 *params,
                                  struct wl_buffer *buffer) {
    (void)params;
    dmabuf_create_state_t *st = (dmabuf_create_state_t *)data;
    st->wl_buf = buffer;
    st->done   = true;
}

static void dmabuf_params_failed(void *data, struct zwp_linux_buffer_params_v1 *params) {
    (void)params;
    dmabuf_create_state_t *st = (dmabuf_create_state_t *)data;
    st->failed = true;
    st->done   = true;
}

static const struct zwp_linux_buffer_params_v1_listener k_dmabuf_params_listener = {
    .created = dmabuf_params_created,
    .failed  = dmabuf_params_failed,
};

int tr_capture_dmabuf_ensure(tr_capture_t *cap, dmabuf_buf_t *b,
                             uint32_t w, uint32_t h, uint32_t drm_fmt) {
    if (b->wl_buf && b->width == w && b->height == h && b->drm_format == drm_fmt) {
        return 0;
    }

    dmabuf_buf_destroy(cap, b);

    if (!cap->gbm_dev || !cap->linux_dmabuf || cap->dmabuf_ver < 1 || w == 0 || h == 0) {
        return -1;
    }

    struct gbm_bo *bo = NULL;
    if (cap->gbm.bo_create_with_modifiers) {
        static const uint64_t k_linear_mod = 0ULL;
        bo = cap->gbm.bo_create_with_modifiers(
            cap->gbm_dev, w, h, drm_fmt, &k_linear_mod, 1U);
    }
    if (!bo) {
        bo = cap->gbm.bo_create(cap->gbm_dev, w, h, drm_fmt,
                                TR_GBM_BO_USE_RENDERING | TR_GBM_BO_USE_LINEAR);
    }
    if (!bo) {
        return -1;
    }

    int fd = cap->gbm.bo_get_fd(bo);
    if (fd < 0) {
        cap->gbm.bo_destroy(bo);
        return -1;
    }

    uint32_t stride = cap->gbm.bo_get_stride(bo);
    uint32_t offset = cap->gbm.bo_get_offset ? cap->gbm.bo_get_offset(bo, 0) : 0;
    uint64_t mod    = cap->gbm.bo_get_modifier ? cap->gbm.bo_get_modifier(bo) : 0;

    if (cap->dmabuf_ver >= 4u && !tr_capture_dmabuf_format_supported(cap, drm_fmt, mod)) {
        close(fd);
        cap->gbm.bo_destroy(bo);
        return -1;
    }

    struct wl_event_queue *q = wl_display_create_queue(cap->dpy);
    if (!q) {
        close(fd);
        cap->gbm.bo_destroy(bo);
        return -1;
    }

    struct zwp_linux_buffer_params_v1 *params =
        zwp_linux_dmabuf_v1_create_params(cap->linux_dmabuf);
    if (!params) {
        wl_event_queue_destroy(q);
        close(fd);
        cap->gbm.bo_destroy(bo);
        return -1;
    }

    dmabuf_create_state_t st;
    memset(&st, 0, sizeof(st));
    wl_proxy_set_queue((struct wl_proxy *)params, q);
    zwp_linux_buffer_params_v1_add_listener(params, &k_dmabuf_params_listener, &st);
    zwp_linux_buffer_params_v1_add(params, fd, 0, offset, stride,
                                   (uint32_t)(mod >> 32),
                                   (uint32_t)(mod & 0xFFFFFFFFU));
    zwp_linux_buffer_params_v1_create(params, (int32_t)w, (int32_t)h, drm_fmt, 0);
    wl_display_roundtrip_queue(cap->dpy, q);
    zwp_linux_buffer_params_v1_destroy(params);

    if (st.wl_buf) {
        wl_proxy_set_queue((struct wl_proxy *)st.wl_buf, NULL);
    }
    wl_event_queue_destroy(q);

    if (!st.done || st.failed || !st.wl_buf) {
        if (st.wl_buf) {
            wl_buffer_destroy(st.wl_buf);
        }
        close(fd);
        cap->gbm.bo_destroy(bo);
        return -1;
    }

    b->bo         = bo;
    b->fd         = fd;
    b->width      = w;
    b->height     = h;
    b->stride     = stride;
    b->offset     = offset;
    b->drm_format = drm_fmt;
    b->modifier   = mod;
    b->id         = (uint64_t)atomic_fetch_add(&g_next_dmabuf_id, 1);
    b->wl_buf     = st.wl_buf;
    return 0;
}

void tr_capture_dmabuf_clear_format_table(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    if (cap->dmabuf_format_table && cap->dmabuf_format_table_size > 0) {
        munmap(cap->dmabuf_format_table, cap->dmabuf_format_table_size);
    }
    cap->dmabuf_format_table      = NULL;
    cap->dmabuf_format_table_size = 0;
}

void tr_capture_dmabuf_set_format_table(tr_capture_t *cap, int32_t fd, uint32_t size) {
    if (!cap) {
        if (fd >= 0) {
            close(fd);
        }
        return;
    }
    tr_capture_dmabuf_clear_format_table(cap);
    if (fd < 0) {
        return;
    }
    if (size >= 16u) {
        void *mapped = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (mapped != MAP_FAILED) {
            cap->dmabuf_format_table      = mapped;
            cap->dmabuf_format_table_size = size;
        }
    }
    close(fd);
}

void tr_capture_dmabuf_clear_formats(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    tr_capture_dmabuf_clear_format_table(cap);
    free(cap->dmabuf_formats);
    cap->dmabuf_formats      = NULL;
    cap->dmabuf_format_count = 0;
    cap->dmabuf_format_cap   = 0;
}

bool tr_capture_dmabuf_format_supported(const tr_capture_t *cap, uint32_t drm_fmt, uint64_t mod) {
    if (!cap || !cap->dmabuf_formats || cap->dmabuf_format_count == 0) {
        return false;
    }
    for (size_t i = 0; i < cap->dmabuf_format_count; i++) {
        if (cap->dmabuf_formats[i].format == drm_fmt &&
            cap->dmabuf_formats[i].modifier == mod) {
            return true;
        }
    }
    return false;
}

void tr_capture_dmabuf_add_tranche_formats(tr_capture_t *cap, const uint16_t *indices, size_t count) {
    if (!cap || !indices || count == 0 ||
        !cap->dmabuf_format_table || cap->dmabuf_format_table_size < 16u) {
        return;
    }
    const uint8_t *table = (const uint8_t *)cap->dmabuf_format_table;
    size_t table_entries = cap->dmabuf_format_table_size / 16u;
    for (size_t i = 0; i < count; i++) {
        size_t idx = indices[i];
        if (idx >= table_entries) {
            continue;
        }
        uint32_t fmt = 0;
        uint64_t mod = 0;
        memcpy(&fmt, table + idx * 16u, sizeof(fmt));
        memcpy(&mod, table + idx * 16u + 8u, sizeof(mod));
        if (tr_capture_dmabuf_format_supported(cap, fmt, mod)) {
            continue;
        }
        if (cap->dmabuf_format_count >= 4096u) {
            break;
        }
        if (cap->dmabuf_format_count == cap->dmabuf_format_cap) {
            size_t next_cap = cap->dmabuf_format_cap ? cap->dmabuf_format_cap * 2u : 64u;
            if (next_cap > 4096u) {
                next_cap = 4096u;
            }
            tr_dmabuf_format_pair_t *grown = (tr_dmabuf_format_pair_t *)realloc(
                cap->dmabuf_formats, next_cap * sizeof(*grown));
            if (!grown) {
                break;
            }
            cap->dmabuf_formats    = grown;
            cap->dmabuf_format_cap = next_cap;
        }
        cap->dmabuf_formats[cap->dmabuf_format_count].format   = fmt;
        cap->dmabuf_formats[cap->dmabuf_format_count].modifier = mod;
        cap->dmabuf_format_count++;
    }
}

void tr_capture_release_dmabufs(tr_capture_t *cap) {
    for (int i = 0; i < TR_BUF_SLOTS; i++) {
        dmabuf_buf_destroy(cap, &cap->dmabufs[i]);
    }
}
