#pragma once

#include "tr_capture_pipewire.h"
#include <pthread.h>
#include <stdatomic.h>
#include <pipewire/pipewire.h>

struct tr_capture_pw {
    atomic_int refcount;
    tr_portal_session_t *portal;
    atomic_int target_fps;
    tr_frame_cb on_frame;
    void *userdata;
    atomic_bool dmabuf_disabled;
    atomic_bool show_cursor;
    atomic_bool stopping;

    pthread_mutex_t ctrl_mu;
    pthread_mutex_t size_mu;
    pthread_cond_t size_cv;
    uint32_t req_width;
    uint32_t req_height;
    uint32_t cur_width;
    uint32_t cur_height;
    uint64_t format_gen;

    struct pw_thread_loop *loop;
    pthread_t loop_tid;
    atomic_bool has_loop_tid;
    struct pw_context *ctx;
    struct pw_core *core;
    struct pw_stream *stream;
    struct spa_hook stream_listener;
    struct spa_source *revoke_event;
    struct spa_source *settle_event;
    struct pw_buffer *last_buffer;

    uint32_t width;
    uint32_t height;
    uint32_t drm_format;
    uint64_t drm_modifier;
    bool has_format;
    bool has_modifier;

    tr_pw_cursor_state_t cursor;
    int32_t cursor_x;
    int32_t cursor_y;
    bool has_cursor_pos;
};
