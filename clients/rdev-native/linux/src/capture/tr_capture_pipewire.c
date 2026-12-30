#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_pipewire.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef TAILREMOTE_HAS_PIPEWIRE
#include <pipewire/pipewire.h>
#include <spa/buffer/buffer.h>
#include <spa/buffer/meta.h>
#if defined(__has_include)
#if __has_include(<spa/param/buffers.h>)
#include <spa/param/buffers.h>
#endif
#endif
#include <spa/param/param.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>

#ifndef SPA_POD_PROP_FLAG_MANDATORY
#define SPA_POD_PROP_FLAG_MANDATORY (1u << 3)
#endif
#ifndef SPA_POD_PROP_FLAG_DONT_FIXATE
#define SPA_POD_PROP_FLAG_DONT_FIXATE (1u << 4)
#endif

_Static_assert((uint32_t)TR_PW_SPA_FMT_RGBX == (uint32_t)SPA_VIDEO_FORMAT_RGBx, "SPA RGBx mismatch");
_Static_assert((uint32_t)TR_PW_SPA_FMT_BGRX == (uint32_t)SPA_VIDEO_FORMAT_BGRx, "SPA BGRx mismatch");
_Static_assert((uint32_t)TR_PW_SPA_FMT_RGBA == (uint32_t)SPA_VIDEO_FORMAT_RGBA, "SPA RGBA mismatch");
_Static_assert((uint32_t)TR_PW_SPA_FMT_BGRA == (uint32_t)SPA_VIDEO_FORMAT_BGRA, "SPA BGRA mismatch");
#endif

#ifdef TAILREMOTE_HAS_PIPEWIRE

#include "tr_capture_pipewire_internal.h"

static pthread_once_t g_pw_cap_init_once = PTHREAD_ONCE_INIT;
static atomic_uint_fast64_t g_pw_dmabuf_seq = 1;

static void init_pw_cap_once(void) {
    pw_init(NULL, NULL);
}

static int64_t mono_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000LL);
}

static bool pw_wants_dmabuf(const tr_capture_pw_t *pw) {
    return !atomic_load(&pw->dmabuf_disabled) && !atomic_load(&pw->show_cursor);
}

static int pw_push_format_params_locked(tr_capture_pw_t *pw,
                                        bool offer_dmabuf,
                                        bool fixated_mod,
                                        uint64_t mod,
                                        enum spa_video_format fix_fmt,
                                        const struct spa_rectangle *fix_size,
                                        const struct spa_fraction *fix_fps,
                                        uint32_t req_w,
                                        uint32_t req_h,
                                        bool include_buf_meta) {
    uint8_t pod_buf[2560];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
    const struct spa_pod *params[6];
    uint32_t n_params = tr_pw_build_enum_format_params(
        &b, params, (uint32_t)atomic_load(&pw->target_fps), offer_dmabuf, fixated_mod,
        mod, fix_fmt, fix_size, fix_fps, req_w, req_h);
    if (include_buf_meta && pw->has_format) {
        n_params += tr_pw_build_buffer_meta_params(&b, &params[n_params],
                                                   offer_dmabuf && pw->has_modifier);
    }
    return pw_stream_update_params(pw->stream, params, n_params);
}

static void update_buffer_params_locked(tr_capture_pw_t *pw) {
    if (!pw || !pw->stream || !pw->has_format) {
        return;
    }
    uint8_t pod_buf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
    const struct spa_pod *params[2];
    uint32_t n = tr_pw_build_buffer_meta_params(&b, params, pw_wants_dmabuf(pw) && pw->has_modifier);
    pw_stream_update_params(pw->stream, params, n);
}

static void renegotiate_format_locked(tr_capture_pw_t *pw) {
    if (!pw || !pw->stream) {
        return;
    }
    uint32_t req_w = pw->req_width;
    uint32_t req_h = pw->req_height;
    if ((req_w == 0u || req_h == 0u) && pw->has_format &&
        tr_portal_session_is_virtual(pw->portal)) {
        req_w = pw->width;
        req_h = pw->height;
    }
    (void)pw_push_format_params_locked(
        pw, pw_wants_dmabuf(pw), false, TR_DRM_FORMAT_MOD_INVALID,
        SPA_VIDEO_FORMAT_UNKNOWN, NULL, NULL, req_w, req_h, true);
}

static void on_stream_state_changed(void *userdata,
                                    enum pw_stream_state old_state,
                                    enum pw_stream_state state,
                                    const char *error) {
    (void)userdata;
    (void)old_state;
    (void)state;
    (void)error;
}

static void on_stream_param_changed(void *userdata, uint32_t id, const struct spa_pod *param) {
    tr_capture_pw_t *pw = (tr_capture_pw_t *)userdata;
    if (!pw || !param || id != SPA_PARAM_Format) {
        return;
    }

    struct spa_video_info info;
    memset(&info, 0, sizeof(info));
    if (spa_format_parse(param, &info.media_type, &info.media_subtype) < 0) {
        return;
    }
    if (info.media_type != SPA_MEDIA_TYPE_video ||
        info.media_subtype != SPA_MEDIA_SUBTYPE_raw) {
        return;
    }
    if (spa_format_video_raw_parse(param, &info.info.raw) < 0) {
        return;
    }

    uint32_t drm_fmt = tr_pw_spa_format_to_drm((uint32_t)info.info.raw.format);
    if (drm_fmt == 0u || info.info.raw.size.width == 0u || info.info.raw.size.height == 0u) {
        return;
    }

    const struct spa_pod_prop *mod_prop =
        spa_pod_find_prop(param, NULL, SPA_FORMAT_VIDEO_modifier);
    if (mod_prop && (mod_prop->flags & SPA_POD_PROP_FLAG_DONT_FIXATE) != 0u) {
        uint64_t chosen = info.info.raw.modifier;
        uint32_t n_vals = 0u;
        uint32_t choice = SPA_CHOICE_None;
        struct spa_pod *vals = spa_pod_get_values(&mod_prop->value, &n_vals, &choice);
        if (vals && vals->type == SPA_TYPE_Long && n_vals > 0u) {
            uint64_t cands[64];
            uint32_t cap_n = n_vals > 64u ? 64u : n_vals;
            const int64_t *raw_vals = (const int64_t *)SPA_POD_BODY(vals);
            for (uint32_t i = 0; i < cap_n; i++) {
                cands[i] = (uint64_t)raw_vals[i];
            }
            chosen = tr_pw_select_dmabuf_modifier(cands, cap_n);
        }

        bool offer_dmabuf = pw_wants_dmabuf(pw) &&
                            chosen != TR_DRM_FORMAT_MOD_INVALID;
        (void)pw_push_format_params_locked(
            pw, offer_dmabuf, offer_dmabuf, chosen,
            info.info.raw.format, &info.info.raw.size, &info.info.raw.framerate,
            pw->req_width, pw->req_height, false);
        return;
    }

    if (mod_prop) {
        pw->drm_modifier = info.info.raw.modifier;
        pw->has_modifier = true;
    } else {
        pw->drm_modifier = TR_DRM_FORMAT_MOD_INVALID;
        pw->has_modifier = false;
    }

    if (pw->last_buffer) {
        pw_stream_queue_buffer(pw->stream, pw->last_buffer);
        pw->last_buffer = NULL;
    }
    pw->width      = info.info.raw.size.width;
    pw->height     = info.info.raw.size.height;
    pw->drm_format = drm_fmt;
    pw->has_format = true;

    pthread_mutex_lock(&pw->size_mu);
    pw->cur_width = pw->width;
    pw->cur_height = pw->height;
    pw->format_gen++;
    pthread_cond_broadcast(&pw->size_cv);
    pthread_mutex_unlock(&pw->size_mu);

    if (tr_portal_session_is_virtual(pw->portal)) {
        tr_portal_session_set_logical_size(pw->portal, pw->width, pw->height);
        tr_portal_virtual_update_actual_size(pw->portal, pw->width, pw->height);
    } else {
        tr_portal_session_update_stream_size(pw->portal, pw->width, pw->height);
    }
    update_buffer_params_locked(pw);
}

static void on_stream_add_buffer(void *userdata, struct pw_buffer *buffer) {
    (void)userdata;
    if (!buffer) {
        return;
    }
    uintptr_t id = (uintptr_t)atomic_fetch_add(&g_pw_dmabuf_seq, 1);
    buffer->user_data = (void *)id;
}

static void on_stream_remove_buffer(void *userdata, struct pw_buffer *buffer) {
    tr_capture_pw_t *pw = userdata;
    if (buffer) {
        if (pw->last_buffer == buffer) pw->last_buffer = NULL;
        buffer->user_data = NULL;
    }
}

static void on_pw_revoke_event(void *userdata, uint64_t count) {
    (void)count;
    tr_capture_pw_t *pw = (tr_capture_pw_t *)userdata;
    if (!pw) {
        return;
    }
    atomic_store(&pw->stopping, true);
    if (pw->stream && pw_stream_get_state(pw->stream, NULL) != PW_STREAM_STATE_UNCONNECTED) {
        pw_stream_disconnect(pw->stream);
    }
}

static void on_portal_session_closed_cb(void *userdata) {
    tr_capture_pw_t *pw = (tr_capture_pw_t *)userdata;
    if (!pw) {
        return;
    }
    atomic_store(&pw->stopping, true);
    pthread_mutex_lock(&pw->size_mu);
    pthread_cond_broadcast(&pw->size_cv);
    pthread_mutex_unlock(&pw->size_mu);
    if (pw->loop && pw->revoke_event) {
        pw_loop_signal_event(pw_thread_loop_get_loop(pw->loop), pw->revoke_event);
    }
}

static void emit_buffer(tr_capture_pw_t *pw, struct pw_buffer *b) {
    struct spa_data *d = &b->buffer->datas[0];
    tr_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.width      = pw->width;
    frame.height     = pw->height;
    frame.drm_format = pw->drm_format;
    frame.dmabuf_fd  = -1;
    frame.pts_us     = mono_us();

    bool want_cursor = atomic_load(&pw->show_cursor);
    if (d->type == SPA_DATA_DmaBuf && d->fd >= 0 &&
        !atomic_load(&pw->dmabuf_disabled) && !want_cursor) {
        uint32_t n_planes = b->buffer->n_datas;
        if (n_planes > TR_FRAME_MAX_PLANES) {
            n_planes = TR_FRAME_MAX_PLANES;
        }
        bool planes_ok = (n_planes > 0u);
        for (uint32_t p = 0; p < n_planes; p++) {
            struct spa_data *pd = &b->buffer->datas[p];
            if (pd->type != SPA_DATA_DmaBuf || pd->fd < 0 || !pd->chunk) {
                planes_ok = false;
                break;
            }
            frame.dmabuf_plane_fds[p] = (int)pd->fd;
            frame.dmabuf_plane_offsets[p] = pd->chunk->offset;
            frame.dmabuf_plane_strides[p] = (pd->chunk->stride > 0)
                ? (uint32_t)pd->chunk->stride
                : (p == 0u ? pw->width * 4u : 0u);
        }
        if (planes_ok) {
            uint64_t buf_id = (uint64_t)(uintptr_t)b->user_data;
            if (buf_id == 0u) {
                buf_id = (uint64_t)atomic_fetch_add(&g_pw_dmabuf_seq, 1);
            }
            frame.dmabuf_num_planes = n_planes;
            frame.stride            = frame.dmabuf_plane_strides[0];
            frame.drm_modifier      = pw->has_modifier ? pw->drm_modifier : TR_DRM_FORMAT_MOD_INVALID;
            frame.dmabuf_id         = buf_id;
            frame.dmabuf_fd         = frame.dmabuf_plane_fds[0];
            frame.is_dmabuf         = true;
            pw->on_frame(&frame, pw->userdata);
        }
    } else if ((d->type == SPA_DATA_MemFd || d->type == SPA_DATA_MemPtr) && d->data != NULL) {
        uint32_t stride = 0u;
        size_t min_size = 0u;
        if (tr_pw_calc_frame_layout(pw->drm_format, pw->width, pw->height,
                                    d->chunk->stride > 0 ? (uint32_t)d->chunk->stride : 0u,
                                    d->chunk->offset,
                                    d->chunk->size,
                                    d->maxsize,
                                    &stride,
                                    &min_size)) {
            const uint8_t *pixels = (const uint8_t *)d->data + d->chunk->offset;
            if (want_cursor && pw->has_cursor_pos) {
                pixels = tr_pw_cursor_state_apply(
                    &pw->cursor, pixels, d->chunk->size,
                    pw->width, pw->height, stride, pw->drm_format,
                    pw->cursor_x, pw->cursor_y);
            }
            frame.stride   = stride;
            frame.shm_data = pixels;
            frame.shm_size = d->chunk->size;
            frame.is_dmabuf = false;
            pw->on_frame(&frame, pw->userdata);
        }
    }

}

static void on_pw_settle_event(void *userdata, uint64_t count) {
    (void)count;
    tr_capture_pw_t *pw = userdata;
    if (!atomic_load(&pw->stopping) && pw->last_buffer) {
        emit_buffer(pw, pw->last_buffer);
    }
}

static void on_stream_process(void *userdata) {
    tr_capture_pw_t *pw = (tr_capture_pw_t *)userdata;
    if (!pw || !pw->stream || atomic_load(&pw->stopping) ||
        !tr_portal_session_is_open(pw->portal)) {
        return;
    }
    if (!atomic_load_explicit(&pw->has_loop_tid, memory_order_relaxed)) {
        pw->loop_tid = pthread_self();
        atomic_store_explicit(&pw->has_loop_tid, true, memory_order_release);
    }

    struct pw_buffer *b;
    while ((b = pw_stream_dequeue_buffer(pw->stream))) {
        if (!pw->has_format || !pw->on_frame || !b->buffer || b->buffer->n_datas < 1) {
            pw_stream_queue_buffer(pw->stream, b);
            continue;
        }
        tr_pw_update_cursor_meta(&pw->cursor, b->buffer,
                                 &pw->cursor_x, &pw->cursor_y, &pw->has_cursor_pos);
        struct spa_data *d = &b->buffer->datas[0];
        if (d->chunk && d->chunk->size > 0 &&
            !(d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED)) {
            if (pw->last_buffer) pw_stream_queue_buffer(pw->stream, pw->last_buffer);
            pw->last_buffer = b;
        } else {
            pw_stream_queue_buffer(pw->stream, b);
        }
    }
    if (pw->last_buffer) emit_buffer(pw, pw->last_buffer);
}

static const struct pw_stream_events k_pw_stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_stream_state_changed,
    .param_changed = on_stream_param_changed,
    .add_buffer    = on_stream_add_buffer,
    .remove_buffer = on_stream_remove_buffer,
    .process       = on_stream_process,
};

tr_capture_pw_t *tr_capture_pw_create_ex(tr_portal_session_t *portal,
                                         uint32_t req_width,
                                         uint32_t req_height,
                                         int target_fps,
                                         bool dmabuf_disabled,
                                         bool show_cursor,
                                         tr_frame_cb on_frame,
                                         void *userdata) {
    if (!portal || !on_frame) {
        return NULL;
    }
    uint32_t node_id = tr_portal_session_stream_node_id(portal);
    if (node_id == 0u) {
        return NULL;
    }
    int pw_fd = tr_portal_session_open_pw_fd(portal);
    if (pw_fd < 0) {
        return NULL;
    }

    pthread_once(&g_pw_cap_init_once, init_pw_cap_once);

    tr_capture_pw_t *pw = (tr_capture_pw_t *)calloc(1, sizeof(*pw));
    if (!pw) {
        close(pw_fd);
        return NULL;
    }
    atomic_init(&pw->refcount, 1);
    pthread_mutex_init(&pw->ctrl_mu, NULL);
    pthread_mutex_init(&pw->size_mu, NULL);
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&pw->size_cv, &cattr);
    pthread_condattr_destroy(&cattr);

    pw->portal     = tr_portal_session_ref(portal);
    pw->req_width  = req_width;
    pw->req_height = req_height;
    atomic_init(&pw->target_fps, target_fps > 0 ? target_fps : 60);
    pw->on_frame   = on_frame;
    pw->userdata   = userdata;
    atomic_init(&pw->dmabuf_disabled, dmabuf_disabled);
    atomic_init(&pw->show_cursor, show_cursor);
    atomic_init(&pw->stopping, false);
    atomic_init(&pw->has_loop_tid, false);
    tr_pw_cursor_state_init(&pw->cursor, show_cursor);

    pw->loop = pw_thread_loop_new("tailremote-pw-cap", NULL);
    if (!pw->loop) {
        close(pw_fd);
        tr_pw_cursor_state_destroy(&pw->cursor);
        tr_portal_session_unref(pw->portal);
        pthread_cond_destroy(&pw->size_cv);
        pthread_mutex_destroy(&pw->size_mu);
        pthread_mutex_destroy(&pw->ctrl_mu);
        free(pw);
        return NULL;
    }

    pw_thread_loop_lock(pw->loop);
    pw->revoke_event = pw_loop_add_event(
        pw_thread_loop_get_loop(pw->loop), on_pw_revoke_event, pw);
    pw->ctx = pw_context_new(pw_thread_loop_get_loop(pw->loop), NULL, 0);
    if (!pw->ctx) {
        close(pw_fd);
        goto fail_locked;
    }

    pw->core = pw_context_connect_fd(pw->ctx, pw_fd, NULL, 0);
    if (!pw->core) {
        goto fail_locked;
    }

    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        NULL);
    pw->stream = pw_stream_new(pw->core, "tailremote-screencast", props);
    if (!pw->stream) {
        goto fail_locked;
    }
    pw_stream_add_listener(pw->stream, &pw->stream_listener, &k_pw_stream_events, pw);

    uint8_t pod_buf[2048];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
    const struct spa_pod *params[4];
    uint32_t n_params = tr_pw_build_enum_format_params(
        &b, params, (uint32_t)atomic_load(&pw->target_fps), pw_wants_dmabuf(pw), false,
        TR_DRM_FORMAT_MOD_INVALID, SPA_VIDEO_FORMAT_UNKNOWN, NULL, NULL,
        req_width, req_height);

    enum pw_stream_flags flags =
        (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS);

    if (pw_stream_connect(pw->stream, PW_DIRECTION_INPUT, node_id, flags, params, n_params) < 0) {
        goto fail_locked;
    }
    pw->settle_event = pw_loop_add_event(pw_thread_loop_get_loop(pw->loop),
                                          on_pw_settle_event, pw);
    if (!pw->settle_event) goto fail_locked;
    if (pw_thread_loop_start(pw->loop) < 0) {
        pw_stream_disconnect(pw->stream);
        goto fail_locked;
    }

    pw_thread_loop_unlock(pw->loop);
    tr_portal_session_add_closed_cb(pw->portal, on_portal_session_closed_cb, pw);
    if (tr_portal_session_is_virtual(pw->portal)) {
        tr_portal_virtual_attach_pw(pw, pw->portal);
    }
    return pw;

fail_locked:
    if (pw->settle_event) {
        pw_loop_destroy_source(pw_thread_loop_get_loop(pw->loop), pw->settle_event);
        pw->settle_event = NULL;
    }
    if (pw->revoke_event) {
        pw_loop_destroy_source(pw_thread_loop_get_loop(pw->loop), pw->revoke_event);
        pw->revoke_event = NULL;
    }
    if (pw->stream) {
        pw_stream_destroy(pw->stream);
        pw->stream = NULL;
    }
    if (pw->core) {
        pw_core_disconnect(pw->core);
        pw->core = NULL;
    }
    if (pw->ctx) {
        pw_context_destroy(pw->ctx);
        pw->ctx = NULL;
    }
    pw_thread_loop_unlock(pw->loop);
    pw_thread_loop_destroy(pw->loop);
    tr_pw_cursor_state_destroy(&pw->cursor);
    tr_portal_session_unref(pw->portal);
    pthread_cond_destroy(&pw->size_cv);
    pthread_mutex_destroy(&pw->size_mu);
    pthread_mutex_destroy(&pw->ctrl_mu);
    free(pw);
    return NULL;
}

tr_capture_pw_t *tr_capture_pw_create(tr_portal_session_t *portal,
                                      int target_fps,
                                      bool dmabuf_disabled,
                                      bool show_cursor,
                                      tr_frame_cb on_frame,
                                      void *userdata) {
    return tr_capture_pw_create_ex(portal, 0u, 0u, target_fps,
                                   dmabuf_disabled, show_cursor, on_frame, userdata);
}

tr_capture_pw_t *tr_capture_pw_ref(tr_capture_pw_t *pw) {
    if (!pw) return NULL;
    atomic_fetch_add(&pw->refcount, 1);
    return pw;
}

void tr_capture_pw_unref(tr_capture_pw_t *pw) {
    if (!pw) return;
    if (atomic_fetch_sub(&pw->refcount, 1) != 1) {
        return;
    }
    if (pw->portal) {
        tr_portal_session_unref(pw->portal);
        pw->portal = NULL;
    }
    tr_pw_cursor_state_destroy(&pw->cursor);
    pthread_cond_destroy(&pw->size_cv);
    pthread_mutex_destroy(&pw->size_mu);
    pthread_mutex_destroy(&pw->ctrl_mu);
    free(pw);
}

bool tr_capture_pw_set_size(tr_capture_pw_t *pw,
                            uint32_t width,
                            uint32_t height,
                            int fps,
                            int timeout_ms) {
    if (!pw || width < 200u || height < 200u || width > 10000u || height > 10000u) {
        return false;
    }
    pthread_mutex_lock(&pw->size_mu);
    if (pw->cur_width == width && pw->cur_height == height &&
        (fps <= 0 || atomic_load(&pw->target_fps) == fps)) {
        pthread_mutex_unlock(&pw->size_mu);
        return true;
    }
    uint64_t start_gen = pw->format_gen;
    pthread_mutex_unlock(&pw->size_mu);

    pthread_mutex_lock(&pw->ctrl_mu);
    if (atomic_load(&pw->stopping) || !pw->loop || !pw->stream) {
        pthread_mutex_unlock(&pw->ctrl_mu);
        return false;
    }
    pw_thread_loop_lock(pw->loop);
    pw->req_width = width;
    pw->req_height = height;
    if (fps > 0) {
        atomic_store(&pw->target_fps, fps);
    }
    int rc = pw_push_format_params_locked(
        pw, pw_wants_dmabuf(pw), false, TR_DRM_FORMAT_MOD_INVALID,
        SPA_VIDEO_FORMAT_UNKNOWN, NULL, NULL, width, height, false);
    pw_thread_loop_unlock(pw->loop);
    pthread_mutex_unlock(&pw->ctrl_mu);

    if (rc < 0) {
        return false;
    }

    int wait_ms = timeout_ms > 0 ? timeout_ms : 3000;
    struct timespec dl;
    clock_gettime(CLOCK_MONOTONIC, &dl);
    dl.tv_sec += wait_ms / 1000;
    dl.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
    if (dl.tv_nsec >= 1000000000L) {
        dl.tv_sec++;
        dl.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&pw->size_mu);
    while (!atomic_load(&pw->stopping) &&
           !(pw->format_gen > start_gen && pw->cur_width == width && pw->cur_height == height)) {
        if (pthread_cond_timedwait(&pw->size_cv, &pw->size_mu, &dl) == ETIMEDOUT) {
            break;
        }
    }
    bool ok = !atomic_load(&pw->stopping) && pw->cur_width == width && pw->cur_height == height;
    pthread_mutex_unlock(&pw->size_mu);
    return ok;
}

void tr_capture_pw_get_size(tr_capture_pw_t *pw, uint32_t *w, uint32_t *h) {
    if (!pw) {
        if (w) *w = 0u;
        if (h) *h = 0u;
        return;
    }
    pthread_mutex_lock(&pw->size_mu);
    if (w) *w = pw->cur_width;
    if (h) *h = pw->cur_height;
    pthread_mutex_unlock(&pw->size_mu);
}

void tr_capture_pw_set_show_cursor(tr_capture_pw_t *pw, bool show) {
    if (!pw) {
        return;
    }
    if (atomic_exchange(&pw->show_cursor, show) != show) {
        pthread_mutex_lock(&pw->ctrl_mu);
        if (!atomic_load(&pw->stopping) && pw->loop) {
            pw_thread_loop_lock(pw->loop);
            tr_pw_cursor_state_set_visible(&pw->cursor, show);
            if (!atomic_load(&pw->dmabuf_disabled)) {
                renegotiate_format_locked(pw);
            }
            pw_thread_loop_unlock(pw->loop);
        }
        pthread_mutex_unlock(&pw->ctrl_mu);
    }
}

void tr_capture_pw_set_fps(tr_capture_pw_t *pw, int fps) {
    if (!pw || fps <= 0) {
        return;
    }
    if (atomic_exchange(&pw->target_fps, fps) != fps) {
        pthread_mutex_lock(&pw->ctrl_mu);
        if (!atomic_load(&pw->stopping) && pw->loop) {
            pw_thread_loop_lock(pw->loop);
            renegotiate_format_locked(pw);
            pw_thread_loop_unlock(pw->loop);
        }
        pthread_mutex_unlock(&pw->ctrl_mu);
    }
}

void tr_capture_pw_disable_dmabuf(tr_capture_pw_t *pw) {
    if (!pw) {
        return;
    }
    if (!atomic_exchange(&pw->dmabuf_disabled, true)) {
        if (atomic_load_explicit(&pw->has_loop_tid, memory_order_acquire) &&
            pthread_equal(pthread_self(), pw->loop_tid)) {
            if (!atomic_load(&pw->stopping) && pw->stream) {
                renegotiate_format_locked(pw);
            }
            return;
        }
        pthread_mutex_lock(&pw->ctrl_mu);
        if (!atomic_load(&pw->stopping) && pw->loop) {
            pw_thread_loop_lock(pw->loop);
            renegotiate_format_locked(pw);
            pw_thread_loop_unlock(pw->loop);
        }
        pthread_mutex_unlock(&pw->ctrl_mu);
    }
}

void tr_capture_pw_request_settle(tr_capture_pw_t *pw) {
    if (pw && pw->loop && pw->settle_event && !atomic_load(&pw->stopping)) {
        pw_loop_signal_event(pw_thread_loop_get_loop(pw->loop), pw->settle_event);
    }
}

void tr_capture_pw_destroy(tr_capture_pw_t *pw) {
    if (!pw) {
        return;
    }
    atomic_store(&pw->stopping, true);
    pthread_mutex_lock(&pw->size_mu);
    pthread_cond_broadcast(&pw->size_cv);
    pthread_mutex_unlock(&pw->size_mu);
    if (pw->portal) {
        if (tr_portal_session_is_virtual(pw->portal)) {
            tr_portal_virtual_detach_pw(pw);
        }
        tr_portal_session_remove_closed_cb(pw->portal, on_portal_session_closed_cb, pw);
    }
    pthread_mutex_lock(&pw->ctrl_mu);
    struct pw_thread_loop *loop = pw->loop;
    pw->loop = NULL;
    if (loop) {
        pw_thread_loop_lock(loop);
        if (pw->settle_event) {
            pw_loop_destroy_source(pw_thread_loop_get_loop(loop), pw->settle_event);
            pw->settle_event = NULL;
        }
        if (pw->last_buffer) {
            pw_stream_queue_buffer(pw->stream, pw->last_buffer);
            pw->last_buffer = NULL;
        }
        if (pw->revoke_event) {
            pw_loop_destroy_source(pw_thread_loop_get_loop(loop), pw->revoke_event);
            pw->revoke_event = NULL;
        }
        if (pw->stream) {
            if (pw_stream_get_state(pw->stream, NULL) != PW_STREAM_STATE_UNCONNECTED) {
                pw_stream_disconnect(pw->stream);
            }
            pw_stream_destroy(pw->stream);
            pw->stream = NULL;
        }
        if (pw->core) {
            pw_core_disconnect(pw->core);
            pw->core = NULL;
        }
        if (pw->ctx) {
            pw_context_destroy(pw->ctx);
            pw->ctx = NULL;
        }
        pw_thread_loop_unlock(loop);
    }
    pthread_mutex_unlock(&pw->ctrl_mu);

    if (loop) {
        pw_thread_loop_stop(loop);
        pw_thread_loop_destroy(loop);
    }
    tr_capture_pw_unref(pw);
}

#else

tr_capture_pw_t *tr_capture_pw_create_ex(tr_portal_session_t *portal, uint32_t req_width,
                                         uint32_t req_height, int target_fps, bool dmabuf_disabled,
                                         bool show_cursor, tr_frame_cb on_frame, void *userdata) {
    (void)portal; (void)req_width; (void)req_height; (void)target_fps;
    (void)dmabuf_disabled; (void)show_cursor; (void)on_frame; (void)userdata;
    return NULL;
}
tr_capture_pw_t *tr_capture_pw_create(tr_portal_session_t *portal, int target_fps,
                                      bool dmabuf_disabled, bool show_cursor,
                                      tr_frame_cb on_frame, void *userdata) {
    return tr_capture_pw_create_ex(portal, 0u, 0u, target_fps, dmabuf_disabled,
                                   show_cursor, on_frame, userdata);
}
tr_capture_pw_t *tr_capture_pw_ref(tr_capture_pw_t *pw) { return pw; }
void tr_capture_pw_unref(tr_capture_pw_t *pw) { (void)pw; }
bool tr_capture_pw_set_size(tr_capture_pw_t *pw, uint32_t w, uint32_t h, int fps, int timeout_ms) {
    (void)pw; (void)w; (void)h; (void)fps; (void)timeout_ms;
    return false;
}
void tr_capture_pw_get_size(tr_capture_pw_t *pw, uint32_t *w, uint32_t *h) {
    (void)pw;
    if (w) *w = 0u;
    if (h) *h = 0u;
}
void tr_capture_pw_set_show_cursor(tr_capture_pw_t *pw, bool show) { (void)pw; (void)show; }
void tr_capture_pw_set_fps(tr_capture_pw_t *pw, int fps) { (void)pw; (void)fps; }
void tr_capture_pw_disable_dmabuf(tr_capture_pw_t *pw) { (void)pw; }
void tr_capture_pw_request_settle(tr_capture_pw_t *pw) { (void)pw; }

void tr_capture_pw_destroy(tr_capture_pw_t *pw) { (void)pw; }

#endif /* TAILREMOTE_HAS_PIPEWIRE */
