#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_internal.h"
#ifdef TAILREMOTE_HAS_X11
#include "x11/tr_x11.h"
#endif
#include "wlr-screencopy-unstable-v1-client-protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#define TR_SETTLE_STEPS 6
static const int k_settle_intervals_ms[TR_SETTLE_STEPS] = {35, 50, 70, 95, 120, 150};

static int64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)ts.tv_nsec / 1000LL;
}

static void emit_slot(tr_capture_t *cap, int slot_idx, bool is_dmabuf,
                      bool was_flipped, bool is_settle, int64_t pts_us) {
    if (!cap->on_frame || slot_idx < 0 || slot_idx >= TR_BUF_SLOTS) {
        return;
    }

    tr_frame_t f;
    memset(&f, 0, sizeof(f));

    if (is_dmabuf) {
        dmabuf_buf_t *db = &cap->dmabufs[slot_idx];
        if (db->fd < 0 || db->width == 0 || db->height == 0) {
            return;
        }
        f.width                   = db->width;
        f.height                  = db->height;
        f.stride                  = db->stride;
        f.drm_format              = db->drm_format;
        f.drm_modifier            = db->modifier;
        f.dmabuf_id               = db->id;
        f.dmabuf_fd               = db->fd;
        f.dmabuf_num_planes       = 1u;
        f.dmabuf_plane_fds[0]     = db->fd;
        f.dmabuf_plane_offsets[0] = db->offset;
        f.dmabuf_plane_strides[0] = db->stride;
        f.shm_data     = NULL;
        f.shm_size     = 0;
        f.pts_us       = pts_us;
        f.is_dmabuf    = true;
        f.is_settle    = is_settle;
        f.y_invert     = was_flipped;
    } else {
        shm_buf_t *buf = &cap->bufs[slot_idx];
        if (!buf->data || buf->size == 0) {
            return;
        }
        const uint8_t *pixels = buf->data;
        if (was_flipped && cap->flip_bufs[slot_idx] && cap->flip_caps[slot_idx] >= buf->size) {
            pixels = cap->flip_bufs[slot_idx];
        }
        f.width        = buf->width;
        f.height       = buf->height;
        f.stride       = buf->stride;
        f.drm_format   = buf->drm_format;
        f.drm_modifier = 0;
        f.dmabuf_fd    = -1;
        f.shm_data     = pixels;
        f.shm_size     = buf->size;
        f.pts_us       = pts_us;
        f.is_dmabuf    = false;
        f.is_settle    = is_settle;
        f.y_invert     = false;
    }

    cap->on_frame(&f, cap->userdata);
}

static void *encode_worker_main(void *arg) {
    tr_capture_t *cap = (tr_capture_t *)arg;
    pthread_mutex_lock(&cap->mb_mu);
    for (;;) {
        while (!cap->mb_stop && !cap->mb_has_new) {
            pthread_cond_wait(&cap->mb_cv, &cap->mb_mu);
        }
        if (cap->mb_stop) {
            break;
        }
        int     idx         = cap->mb_idx;
        bool    is_dmabuf   = cap->mb_is_dmabuf;
        bool    was_flipped = cap->mb_was_flipped;
        bool    is_settle   = cap->mb_is_settle;
        int64_t pts_us      = cap->mb_pts_us;
        cap->mb_has_new     = false;
        cap->worker_idx     = idx;
        pthread_mutex_unlock(&cap->mb_mu);

        emit_slot(cap, idx, is_dmabuf, was_flipped, is_settle, pts_us);

        pthread_mutex_lock(&cap->mb_mu);
        cap->worker_idx = -1;
        pthread_cond_broadcast(&cap->mb_cv);
    }
    cap->worker_idx = -1;
    pthread_mutex_unlock(&cap->mb_mu);
    return NULL;
}

static void stop_encode_worker(tr_capture_t *cap) {
    if (!cap->worker_started) {
        return;
    }
    pthread_mutex_lock(&cap->mb_mu);
    cap->mb_stop = true;
    pthread_cond_broadcast(&cap->mb_cv);
    pthread_mutex_unlock(&cap->mb_mu);
    pthread_join(cap->worker_thread, NULL);
    cap->worker_started = false;
}

static void *capture_thread_main(void *arg) {
    tr_capture_t *cap = (tr_capture_t *)arg;

    if (!tr_capture_open_wayland(cap)) {
        atomic_store(&cap->active, false);
        tr_capture_release_cursor_hide(cap);
        return NULL;
    }

    pthread_mutex_lock(&cap->mb_mu);
    cap->mb_stop        = false;
    cap->mb_has_frame   = false;
    cap->mb_has_new     = false;
    cap->mb_is_settle   = false;
    cap->mb_is_dmabuf   = false;
    cap->mb_was_flipped = false;
    cap->mb_idx         = -1;
    cap->worker_idx     = -1;
    cap->mb_pts_us      = 0;
    pthread_mutex_unlock(&cap->mb_mu);

    if (pthread_create(&cap->worker_thread, NULL, encode_worker_main, cap) != 0) {
        tr_capture_close_wayland(cap);
        atomic_store(&cap->active, false);
        tr_capture_release_cursor_hide(cap);
        return NULL;
    }
    cap->worker_started = true;

    int fps = atomic_load(&cap->target_fps);
    if (fps <= 0) fps = 60;
    int64_t frame_interval_us = 1000000LL / (int64_t)fps;
    int64_t next_capture_us   = 0;
    int64_t last_ready_us     = 0;
    int64_t last_emit_us      = 0;
    int     settle_remaining  = 0;
    bool    has_any_frame     = false;

    cap->capture_idx     = 0;
    cap->use_damage_next = false;

    tr_capture_start_frame(cap);

    int wl_fd = wl_display_get_fd(cap->dpy);

    while (!atomic_load(&cap->stop_req)) {
        int cur_fps = atomic_load(&cap->target_fps);
        if (cur_fps <= 0) cur_fps = 60;
        if (cur_fps != fps) {
            fps = cur_fps;
            frame_interval_us = 1000000LL / (int64_t)fps;
            int64_t now_fps = mono_us();
            if (next_capture_us > now_fps) {
                next_capture_us = now_fps;
            }
        }
        while (wl_display_prepare_read(cap->dpy) != 0) {
            if (wl_display_dispatch_pending(cap->dpy) < 0) {
                goto exit_loop;
            }
        }
        if (wl_display_flush(cap->dpy) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(cap->dpy);
            break;
        }

        int64_t now = mono_us();
        int64_t next_wake_us = now + 250000LL;

        if (cap->frame_done || cap->frame_failed) {
            next_wake_us = now;
        }
        if (cap->target_output && !cap->active_frame && next_capture_us < next_wake_us) {
            next_wake_us = next_capture_us;
        }
        if (settle_remaining > 0 && has_any_frame) {
            int idx = TR_SETTLE_STEPS - settle_remaining;
            if (idx < 0) idx = 0;
            if (idx >= TR_SETTLE_STEPS) idx = TR_SETTLE_STEPS - 1;
            int64_t settle_due = last_emit_us + (int64_t)k_settle_intervals_ms[idx] * 1000LL;
            if (settle_due < next_wake_us) {
                next_wake_us = settle_due;
            }
        }

        int timeout_ms = 0;
        if (next_wake_us > now) {
            int64_t delta_ms = (next_wake_us - now + 999LL) / 1000LL;
            timeout_ms = (delta_ms > 250) ? 250 : (int)delta_ms;
        }

        struct pollfd pfds[2];
        pfds[0].fd      = wl_fd;
        pfds[0].events  = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd      = cap->wake_fd;
        pfds[1].events  = POLLIN;
        pfds[1].revents = 0;

        int prc = poll(pfds, 2, timeout_ms);
        if (prc > 0 && (pfds[0].revents & POLLIN)) {
            if (wl_display_read_events(cap->dpy) < 0 ||
                wl_display_dispatch_pending(cap->dpy) < 0) {
                break;
            }
        } else {
            wl_display_cancel_read(cap->dpy);
            if (prc < 0 && errno != EINTR) {
                break;
            }
        }

        if (pfds[0].revents & (POLLERR | POLLHUP)) {
            break;
        }

        if (prc > 0 && (pfds[1].revents & POLLIN)) {
            uint64_t v = 0;
            ssize_t ign = read(cap->wake_fd, &v, sizeof(v));
            (void)ign;
        }

        if (atomic_load(&cap->stop_req)) {
            break;
        }

        if (atomic_exchange(&cap->cursor_dirty, false)) {
            if (cap->active_frame) {
                zwlr_screencopy_frame_v1_destroy(cap->active_frame);
                cap->active_frame = NULL;
            }
            cap->frame_done      = false;
            cap->frame_failed    = false;
            cap->use_damage_next = false;
            tr_capture_start_frame(cap);
            wl_display_flush(cap->dpy);
        }

        if (atomic_exchange(&cap->settle_req, false)) {
            settle_remaining = TR_SETTLE_STEPS;
            last_emit_us     = mono_us() - (int64_t)k_settle_intervals_ms[0] * 1000LL;
        }

        if (cap->frame_done) {
            cap->frame_done = false;
            int64_t t_ready = mono_us();
            int     done_idx = cap->capture_idx;

            bool flipped = (cap->frame_flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0;
            if (!cap->active_is_dmabuf && flipped) {
                shm_buf_t *buf = &cap->bufs[done_idx];
                if (buf->data && buf->size > 0) {
                    if (cap->flip_caps[done_idx] < buf->size) {
                        uint8_t *nb = (uint8_t *)realloc(cap->flip_bufs[done_idx], buf->size);
                        if (nb) {
                            cap->flip_bufs[done_idx] = nb;
                            cap->flip_caps[done_idx] = buf->size;
                        }
                    }
                    if (cap->flip_bufs[done_idx] && cap->flip_caps[done_idx] >= buf->size) {
                        for (uint32_t y = 0; y < buf->height; y++) {
                            memcpy(cap->flip_bufs[done_idx] + (size_t)y * buf->stride,
                                   buf->data + (size_t)(buf->height - 1U - y) * buf->stride,
                                   buf->stride);
                        }
                    } else {
                        flipped = false;
                    }
                }
            }

            pthread_mutex_lock(&cap->mb_mu);
            cap->mb_idx         = done_idx;
            cap->mb_is_dmabuf   = cap->active_is_dmabuf;
            cap->mb_was_flipped = flipped;
            cap->mb_pts_us      = t_ready;
            cap->mb_has_frame   = true;
            cap->mb_has_new     = true;
            cap->mb_is_settle   = false;
            int next_idx = done_idx;
            for (int i = 0; i < TR_BUF_SLOTS; i++) {
                if (i != cap->mb_idx && i != cap->worker_idx) {
                    next_idx = i;
                    break;
                }
            }
            cap->capture_idx = next_idx;
            pthread_cond_signal(&cap->mb_cv);
            pthread_mutex_unlock(&cap->mb_mu);

            has_any_frame        = true;
            cap->use_damage_next = (cap->screencopy_ver >= 2);

            bool need_pace = (cap->monitor_hz > 0 && fps < cap->monitor_hz);
            bool pace_ok   = !need_pace || (last_ready_us == 0) ||
                             (t_ready - last_ready_us >= frame_interval_us - 2000LL);
            last_ready_us = t_ready;
            if (pace_ok && !atomic_load(&cap->stop_req)) {
                tr_capture_start_frame(cap);
                wl_display_flush(cap->dpy);
                next_capture_us = t_ready;
            } else {
                next_capture_us = t_ready + frame_interval_us - 2000LL;
            }

            last_emit_us     = t_ready;
            settle_remaining = TR_SETTLE_STEPS;
        } else if (cap->frame_failed) {
            cap->frame_failed    = false;
            cap->use_damage_next = false;
            if (cap->active_is_dmabuf) {
                cap->active_is_dmabuf = false;
                atomic_store(&cap->dmabuf_disabled, true);
                pthread_mutex_lock(&cap->mb_mu);
                cap->mb_has_new   = false;
                cap->mb_has_frame = false;
                cap->mb_idx       = -1;
                while (cap->worker_idx >= 0 && !cap->mb_stop) {
                    pthread_cond_wait(&cap->mb_cv, &cap->mb_mu);
                }
                pthread_mutex_unlock(&cap->mb_mu);
                has_any_frame = false;
                tr_capture_release_dmabufs(cap);
                next_capture_us = mono_us();
            } else {
                next_capture_us = mono_us() + 50000LL;
            }
        }

        int64_t t_now = mono_us();
        if (!cap->active_frame && !cap->frame_done && !cap->frame_failed && t_now >= next_capture_us) {
            tr_capture_start_frame(cap);
            wl_display_flush(cap->dpy);
        }

        if (settle_remaining > 0 && has_any_frame) {
            int idx = TR_SETTLE_STEPS - settle_remaining;
            if (idx < 0) idx = 0;
            if (idx >= TR_SETTLE_STEPS) idx = TR_SETTLE_STEPS - 1;
            if (t_now >= last_emit_us + (int64_t)k_settle_intervals_ms[idx] * 1000LL) {
                pthread_mutex_lock(&cap->mb_mu);
                if (cap->mb_has_frame && !cap->mb_has_new && cap->worker_idx < 0) {
                    cap->mb_is_settle = true;
                    cap->mb_pts_us    = t_now;
                    cap->mb_has_new   = true;
                    pthread_cond_signal(&cap->mb_cv);
                }
                pthread_mutex_unlock(&cap->mb_mu);
                settle_remaining--;
                last_emit_us = t_now;
            }
        }
    }

exit_loop:
    stop_encode_worker(cap);
    tr_capture_close_wayland(cap);
    atomic_store(&cap->active, false);
    tr_capture_release_cursor_hide(cap);
    return NULL;
}

static void wake_capture_thread(tr_capture_t *cap) {
    if (cap && cap->wake_fd >= 0) {
        uint64_t one = 1;
        ssize_t ign = write(cap->wake_fd, &one, sizeof(one));
        (void)ign;
    }
}

tr_capture_t *tr_capture_create(const char *display_id, int target_fps,
                                tr_frame_cb on_frame, void *userdata) {
    if (!on_frame) {
        return NULL;
    }

    tr_capture_t *cap = (tr_capture_t *)calloc(1, sizeof(*cap));
    if (!cap) {
        return NULL;
    }
    for (int i = 0; i < TR_BUF_SLOTS; i++) {
        cap->bufs[i].fd    = -1;
        cap->dmabufs[i].fd = -1;
    }
    cap->drm_fd        = -1;
    cap->mb_idx        = -1;
    cap->worker_idx    = -1;
    pthread_mutex_init(&cap->mb_mu, NULL);
    pthread_cond_init(&cap->mb_cv, NULL);
    cap->wake_fd       = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (cap->wake_fd < 0) {
        pthread_cond_destroy(&cap->mb_cv);
        pthread_mutex_destroy(&cap->mb_mu);
        free(cap);
        return NULL;
    }

    if (display_id && display_id[0] != '\0') {
        snprintf(cap->display_id, sizeof(cap->display_id), "%s", display_id);
    }
    atomic_init(&cap->target_fps, target_fps > 0 ? target_fps : 60);
    cap->on_frame   = on_frame;
    cap->userdata   = userdata;
    atomic_init(&cap->active, false);
    atomic_init(&cap->is_headless, is_headless_display_id(cap->display_id));
    cap->cursor_hidden_acquired = false;
    atomic_init(&cap->stop_req, false);
    atomic_init(&cap->settle_req, false);
    atomic_init(&cap->show_cursor, false);
    atomic_init(&cap->cursor_dirty, false);
    atomic_init(&cap->dmabuf_disabled, false);
    atomic_init(&cap->selected_render_idx, 0);
    return cap;
}

int tr_capture_start(tr_capture_t *cap) {
    if (!cap || cap->started) {
        return -1;
    }
    tr_capture_wake_dpms();
    atomic_store(&cap->stop_req, false);
    atomic_store(&cap->active, true);

    tr_capture_backend_t backend = tr_capture_detect_backend();
    if (backend == TR_CAPTURE_BACKEND_PORTAL) {
        bool want_virtual = tr_portal_virtual_is_id(cap->display_id);
        uint32_t req_w = 0u, req_h = 0u;
        tr_portal_session_t *ps = want_virtual
            ? tr_portal_virtual_acquire(&req_w, &req_h)
            : tr_portal_session_open(atomic_load(&cap->show_cursor));
        if (!ps) {
            atomic_store(&cap->active, false);
            return -1;
        }
        tr_capture_pw_t *pw = tr_capture_pw_create_ex(
            ps, req_w, req_h, atomic_load(&cap->target_fps), atomic_load(&cap->dmabuf_disabled),
            atomic_load(&cap->show_cursor), cap->on_frame, cap->userdata);
        if (!pw) {
            if (!want_virtual) {
                tr_portal_session_close(ps);
            }
            tr_portal_session_unref(ps);
            atomic_store(&cap->active, false);
            return -1;
        }
        cap->portal_session = ps;
        cap->pw_cap = pw;
        cap->use_portal = true;
        cap->portal_is_virtual = want_virtual;
        cap->started = true;
        return 0;
    }

    void *(*capture_main)(void *) = capture_thread_main;
#ifdef TAILREMOTE_HAS_X11
    if (backend == TR_CAPTURE_BACKEND_X11) capture_main = tr_x11_capture_main;
#endif
    if (pthread_create(&cap->thread, NULL, capture_main, cap) != 0) {
        atomic_store(&cap->active, false);
        return -1;
    }
    cap->started = true;
    tr_capture_sync_cursor_hide(cap);
    return 0;
}

void tr_capture_stop(tr_capture_t *cap) {
    if (!cap || !cap->started) {
        return;
    }
    atomic_store(&cap->stop_req, true);
    atomic_store(&cap->active, false);
    if (cap->use_portal) {
        if (cap->pw_cap) {
            tr_capture_pw_destroy(cap->pw_cap);
            cap->pw_cap = NULL;
        }
        if (cap->portal_session) {
            if (!cap->portal_is_virtual) {
                tr_portal_session_close(cap->portal_session);
            }
            tr_portal_session_unref(cap->portal_session);
            cap->portal_session = NULL;
        }
        cap->use_portal = false;
        cap->portal_is_virtual = false;
        cap->started = false;
        return;
    }
    wake_capture_thread(cap);
    pthread_join(cap->thread, NULL);
    cap->started = false;
    tr_capture_release_cursor_hide(cap);
}

void tr_capture_set_show_cursor(tr_capture_t *cap, bool show) {
    if (!cap) {
        return;
    }
    bool changed = (atomic_exchange(&cap->show_cursor, show) != show);
    if (cap->use_portal) {
        if (changed && cap->pw_cap) {
            tr_capture_pw_set_show_cursor(cap->pw_cap, show);
        }
        return;
    }
    tr_capture_sync_cursor_hide(cap);
    if (changed) {
        atomic_store(&cap->cursor_dirty, true);
        wake_capture_thread(cap);
    }
}

void tr_capture_set_fps(tr_capture_t *cap, int fps) {
    if (!cap || fps <= 0) {
        return;
    }
    int prev = atomic_exchange(&cap->target_fps, fps);
    if (cap->use_portal) {
        if (cap->pw_cap) {
            tr_capture_pw_set_fps(cap->pw_cap, fps);
        }
        return;
    }
    if (prev == fps) {
        return;
    }
    wake_capture_thread(cap);
}

void tr_capture_disable_dmabuf(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    if (!atomic_exchange(&cap->dmabuf_disabled, true)) {
        if (cap->use_portal && cap->pw_cap) {
            tr_capture_pw_disable_dmabuf(cap->pw_cap);
            return;
        }
        atomic_store(&cap->cursor_dirty, true);
        wake_capture_thread(cap);
    }
}

void tr_capture_request_settle(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    if (cap->use_portal) {
        tr_capture_pw_request_settle(cap->pw_cap);
        return;
    }
    atomic_store(&cap->settle_req, true);
    wake_capture_thread(cap);
}

int tr_capture_get_drm_render_idx(const tr_capture_t *cap) {
    if (!cap || cap->use_portal) {
        return 0;
    }
    return atomic_load(&cap->selected_render_idx);
}

struct tr_portal_session *tr_capture_get_portal_session(tr_capture_t *cap) {
    if (!cap || !cap->use_portal) {
        return NULL;
    }
    return cap->portal_session;
}

void tr_capture_destroy(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    tr_capture_stop(cap);
    tr_capture_release_cursor_hide(cap);
    if (cap->wake_fd >= 0) {
        close(cap->wake_fd);
        cap->wake_fd = -1;
    }
    pthread_cond_destroy(&cap->mb_cv);
    pthread_mutex_destroy(&cap->mb_mu);
    free(cap);
}
