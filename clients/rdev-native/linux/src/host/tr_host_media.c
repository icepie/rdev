#include "tr_host_internal.h"
#include "transfer_pacer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float read_le_f32(const uint8_t *p) {
    uint32_t u = read_le32(p);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static void on_encoded_packet(const tr_encoded_pkt_t *pkt, void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || !s->rtc || !pkt || !pkt->data || pkt->size == 0) return;
    if (s->enc && tr_encoder_codec(s->enc) != s->codec) return;

    if (s->first_video_pts_us == 0) s->first_video_pts_us = pkt->pts_us;
    int64_t delta_us = pkt->pts_us - s->first_video_pts_us;
    if (delta_us < 0) delta_us = 0;
    uint32_t rtp_ts = (uint32_t)(((uint64_t)delta_us * 90ULL) / 1000ULL);

    tailrtc_video_frame_t vf;
    memset(&vf, 0, sizeof(vf));
    vf.codec = (s->codec == TR_CODEC_HEVC) ? TAILRTC_CODEC_H265 : TAILRTC_CODEC_H264;
    vf.data = pkt->data;
    vf.len = pkt->size;
    vf.is_avcc = 0; /* Annex-B bitstream from tr_encoder */
    vf.rtp_timestamp_90khz = rtp_ts;
    vf.is_keyframe = pkt->is_keyframe ? 1 : 0;

    tailrtc_send_video_frame_ex(s->rtc, &vf);
    atomic_fetch_add(&s->frames_encoded, 1);
    s->total_encode_sec += pkt->encode_ms / 1000.0;
}

static void on_capture_frame(const tr_frame_t *frame, void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || !frame || frame->width == 0 || frame->height == 0) return;
    if (!atomic_load(&s->connected) || atomic_load(&s->tearing_down)) return;

    pthread_mutex_lock(&s->media_mu);
    bool congested = false;
    bool bitrate_updated = false;
    if (atomic_exchange_explicit(&s->pending_bitrate_dirty, false, memory_order_acquire)) {
        uint32_t bitrate_bps = atomic_load_explicit(&s->pending_bitrate_bps, memory_order_relaxed);
        uint32_t cap = s->max_bitrate_bps > 0 ? s->max_bitrate_bps : bitrate_bps;
        uint32_t clamped = bitrate_bps < 300000u ? 300000u : bitrate_bps;
        if (cap > 0 && clamped > cap) {
            clamped = cap;
        }
        uint32_t effective_prev = (cap > 0 && s->target_bitrate_bps > cap) ? cap : s->target_bitrate_bps;
        congested = tr_pacer_bitrate_dropped(effective_prev, clamped);
        s->target_bitrate_bps = clamped;
        bitrate_updated = true;
    }

    int cur_fps = s->fps > 0 ? s->fps : 60;
    uint32_t enc_w = frame->width;
    uint32_t enc_h = frame->height;
    tr_capture_fit_size(frame->width, frame->height, cur_fps,
                        &s->capture_limits, s->max_capture_width, s->max_capture_height,
                        &enc_w, &enc_h);

    if (!s->enc || s->frame_width != enc_w || s->frame_height != enc_h || s->enc_fps != cur_fps) {
        if (s->enc) {
            tr_encoder_destroy(s->enc);
            s->enc = NULL;
        }
        tr_encoder_cfg_t ecfg;
        memset(&ecfg, 0, sizeof(ecfg));
        ecfg.codec = s->codec;
        ecfg.width = enc_w;
        ecfg.height = enc_h;
        ecfg.fps = (uint32_t)cur_fps;
        ecfg.bitrate_bps = s->target_bitrate_bps > 0 ? s->target_bitrate_bps : s->max_bitrate_bps;
        ecfg.h264_profile_idc = 100; /* High profile */
        ecfg.h264_profile_iop = 0;
        ecfg.preferred_render_idx = s->cap ? tr_capture_get_drm_render_idx(s->cap) : 0;

        s->enc = tr_encoder_create(&ecfg, on_encoded_packet, s);
        if (!s->enc) {
            snprintf(s->last_error, sizeof(s->last_error), "Video encoder initialization failed");
            pthread_mutex_unlock(&s->media_mu);
            if (congested) {
                tailhttp_pacer_note_congestion();
            }
            return;
        }
        s->frame_width = enc_w;
        s->frame_height = enc_h;
        s->enc_fps = cur_fps;
        const char *bname = tr_encoder_backend_name(s->enc);
        snprintf(s->backend, sizeof(s->backend), "%s", bname ? bname : "sw_h264");
        atomic_store(&s->force_idr, true);
    } else if (bitrate_updated) {
        tr_encoder_set_bitrate(s->enc, s->target_bitrate_bps);
    }

    bool idr = atomic_exchange(&s->force_idr, false);
    int enc_rc = tr_encoder_encode(s->enc, frame, idr);
    const char *cur_backend = tr_encoder_backend_name(s->enc);
    if (cur_backend && strcmp(s->backend, cur_backend) != 0) {
        snprintf(s->backend, sizeof(s->backend), "%s", cur_backend);
    }
    if (tr_encoder_codec(s->enc) != s->codec) {
        atomic_store(&s->codec_mismatch, true);
        if (!s->codec_renegotiate_sent && s->rtc) {
            static const char k_reneg[] = "display-configuration-changed";
            if (tailrtc_send_datachannel(s->rtc, k_reneg, sizeof(k_reneg) - 1u) == 0) {
                s->codec_renegotiate_sent = true;
            }
        }
    }
    if (enc_rc != 0) {
        if (frame->is_dmabuf && s->cap) {
            atomic_store(&s->capture_dmabuf, false);
            tr_capture_disable_dmabuf(s->cap);
        } else {
            snprintf(s->last_error, sizeof(s->last_error), "Frame encode error");
        }
    } else {
        s->last_error[0] = '\0';
        atomic_store(&s->capture_dmabuf, frame->is_dmabuf);
    }
    pthread_mutex_unlock(&s->media_mu);
    if (congested) {
        tailhttp_pacer_note_congestion();
    }
}

static void on_audio_packet(const uint8_t *opus_data, size_t opus_len,
                            int64_t pts_us, void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || !s->rtc || !opus_data || opus_len == 0) return;
    if (s->first_audio_pts_us == 0) s->first_audio_pts_us = pts_us;
    int64_t delta_us = pts_us - s->first_audio_pts_us;
    if (delta_us < 0) delta_us = 0;
    uint32_t rtp_ts = (uint32_t)(((uint64_t)delta_us * 48ULL) / 1000ULL);
    tailrtc_send_audio_packet(s->rtc, opus_data, opus_len, rtp_ts);
}

static void on_rtc_connected(void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || atomic_load(&s->tearing_down)) return;
    atomic_store(&s->connected, true);
    atomic_store(&s->disconnected_ms, 0);
    atomic_store(&s->force_idr, true);
    pthread_mutex_lock(&s->media_mu);
    if (!atomic_load(&s->tearing_down)) {
        if (!atomic_exchange(&s->pacer_active, true)) {
            tailhttp_pacer_session_started();
        }
        if (s->cap) {
            tr_capture_request_settle(s->cap);
        }
    }
    pthread_mutex_unlock(&s->media_mu);
    pthread_mutex_lock(&s->host->mu);
    tr_host_refresh_idle_inhibit_locked(s->host);
    pthread_mutex_unlock(&s->host->mu);
    tr_host_sync_sleep_inhibit(s->host);
}

static void on_rtc_disconnected(void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s) return;
    atomic_store(&s->connected, false);
    atomic_store(&s->disconnected_ms, tr_host_now_ms());
    pthread_mutex_lock(&s->media_mu);
    if (atomic_exchange(&s->pacer_active, false)) {
        tailhttp_pacer_session_ended();
    }
    pthread_mutex_unlock(&s->media_mu);
    if (atomic_load(&s->tearing_down)) return;
    tr_input_t *in = s->input ? s->input : (s->host ? s->host->input : NULL);
    if (in) {
        tr_input_release_all(in);
    }
    pthread_mutex_lock(&s->host->mu);
    tr_host_refresh_idle_inhibit_locked(s->host);
    pthread_mutex_unlock(&s->host->mu);
    tr_host_sync_sleep_inhibit(s->host);
}

static void on_rtc_request_keyframe(void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s) return;
    atomic_store(&s->force_idr, true);
}

static void on_rtc_target_bitrate(void *userdata, uint32_t bitrate_bps) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s) return;
    atomic_store_explicit(&s->pending_bitrate_bps, bitrate_bps, memory_order_relaxed);
    atomic_store_explicit(&s->pending_bitrate_dirty, true, memory_order_release);
}

void tr_host_media_on_datachannel_open(tr_session_t *s, const char *label) {
    if (!s || !s->rtc || !label) return;
    if (strcmp(label, "input") == 0) {
        const uint8_t msg[2] = { 0x10u, 0u };
        tailrtc_send_datachannel_binary(s->rtc, msg, sizeof(msg));
        if (atomic_load(&s->codec_mismatch)) {
            static const char k_reneg[] = "display-configuration-changed";
            pthread_mutex_lock(&s->media_mu);
            if (!s->codec_renegotiate_sent &&
                tailrtc_send_datachannel(s->rtc, k_reneg, sizeof(k_reneg) - 1u) == 0) {
                s->codec_renegotiate_sent = true;
            }
            pthread_mutex_unlock(&s->media_mu);
        }
    }
}

static void on_rtc_datachannel_open(void *userdata, const char *label) {
    tr_host_media_on_datachannel_open((tr_session_t *)userdata, label);
}

void tr_host_media_on_datachannel_message(tr_session_t *s, const uint8_t *data, size_t len) {
    if (!s || !data || len == 0) return;

    uint8_t op = data[0];
    tr_input_t *in = s->input ? s->input : (s->host ? s->host->input : NULL);

    if (op == 0x01 && len == 10 && in) {
        uint32_t seq = read_le32(data + 6);
        if (seq != 0 && s->last_pointer_seq != 0 && (int32_t)(seq - s->last_pointer_seq) <= 0) {
            return;
        }
        s->last_pointer_seq = seq;
        double nx = (double)read_le16(data + 2) / 65535.0;
        double ny = (double)read_le16(data + 4) / 65535.0;
        tr_input_mouse_move(in, nx, ny);
        return;
    }
    if ((op == 0x02 || op == 0x03) && len == 11 && in) {
        uint8_t button = data[2];
        double nx = (double)read_le16(data + 3) / 65535.0;
        double ny = (double)read_le16(data + 5) / 65535.0;
        s->last_pointer_seq = read_le32(data + 7);
        tr_input_mouse_move(in, nx, ny);
        tr_input_mouse_button(in, button, op == 0x02);
        return;
    }
    if (op == 0x04 && len == 15 && in) {
        uint8_t flags = data[2];
        if (flags & 0x02) {
            double nx = (double)read_le16(data + 3) / 65535.0;
            double ny = (double)read_le16(data + 5) / 65535.0;
            tr_input_mouse_move(in, nx, ny);
        }
        float dx = read_le_f32(data + 7);
        float dy = read_le_f32(data + 11);
        tr_input_mouse_wheel(in, (double)dx, (double)dy);
        return;
    }
    if ((op == 0x05 || op == 0x06) && len >= 5 && in) {
        uint8_t mods = data[1];
        uint8_t code_len = data[3];
        if ((size_t)4 + code_len <= len) {
            char code[256];
            memcpy(code, data + 4, code_len);
            code[code_len] = '\0';
            tr_input_key(in, code, op == 0x05, mods);
        }
        return;
    }
    if (op == 0x07 && len >= 3 && in) {
        uint16_t byte_len = read_le16(data + 1);
        if (byte_len > 0 && (size_t)3 + byte_len <= len) {
            char stack_buf[512];
            char *buf = stack_buf;
            if ((size_t)byte_len >= sizeof(stack_buf)) {
                buf = (char *)malloc((size_t)byte_len + 1u);
                if (!buf) return;
            }
            size_t out_len = 0;
            for (size_t i = 0; i < (size_t)byte_len; i++) {
                if (data[3 + i] != 0) buf[out_len++] = (char)data[3 + i];
            }
            buf[out_len] = '\0';
            if (out_len > 0) tr_input_text(in, buf);
            if (buf != stack_buf) free(buf);
        }
        return;
    }
    if (op == 0x08 && len == 11 && in) {
        uint8_t phase_raw = data[1];
        if (phase_raw > 2) return;
        tr_magnify_phase_t phase = (phase_raw == 0) ? TR_MAGNIFY_BEGIN
                                 : (phase_raw == 1) ? TR_MAGNIFY_CHANGE
                                                    : TR_MAGNIFY_END;
        bool has_pos = (data[2] & 0x01u) != 0;
        double nx = has_pos ? (double)read_le16(data + 3) / 65535.0 : 0.5;
        double ny = has_pos ? (double)read_le16(data + 5) / 65535.0 : 0.5;
        float amount_f = read_le_f32(data + 7);
        double amount = isfinite(amount_f) ? (double)amount_f : 0.0;
        tr_input_magnify(in, phase, has_pos, nx, ny, amount);
        return;
    }

    if (len == 16 && memcmp(data, "request-keyframe", 16) == 0) {
        atomic_store(&s->force_idr, true);
        pthread_mutex_lock(&s->media_mu);
        if (s->cap) tr_capture_request_settle(s->cap);
        pthread_mutex_unlock(&s->media_mu);
        return;
    }
    if (len == 11 && memcmp(data, "video-ready", 11) == 0) {
        return;
    }
}

static void on_rtc_datachannel_message(void *userdata, const uint8_t *data, size_t len) {
    tr_host_media_on_datachannel_message((tr_session_t *)userdata, data, len);
}

tailrtc_t *tr_host_create_rtc(tr_session_t *s) {
    tailrtc_config_t rcfg;
    memset(&rcfg, 0, sizeof(rcfg));
    rcfg.user_data = s;
    rcfg.on_connected = on_rtc_connected;
    rcfg.on_disconnected = on_rtc_disconnected;
    rcfg.on_request_keyframe = on_rtc_request_keyframe;
    rcfg.on_target_bitrate = on_rtc_target_bitrate;
    rcfg.on_datachannel_open = on_rtc_datachannel_open;
    rcfg.on_datachannel_message = on_rtc_datachannel_message;
    rcfg.max_bitrate_bps = s->max_bitrate_bps;
    rcfg.min_bitrate_bps = 300000u;
    rcfg.mtu = 1200;
    rcfg.tailscale_only = (!s->direct && !s->host->cfg.allow_local_offer && !s->host->cfg.rdev_mode) ? 1 : 0;

    return tailrtc_create(&rcfg);
}

tr_capture_t *tr_host_create_capture(tr_session_t *s) {
    tr_capture_t *new_cap = tr_capture_create(s->display_id, s->fps, on_capture_frame, s);
    if (new_cap) tr_capture_set_show_cursor(new_cap, s->show_cursor);
    return new_cap;
}

void tr_host_start_audio(tr_session_t *s) {
    s->audio = tr_audio_create(on_audio_packet, s);
    if (s->audio) tr_audio_start(s->audio);
}

void tr_host_teardown_session_resources(tr_session_t *s) {
    if (!s) return;
    atomic_store(&s->tearing_down, true);
    atomic_store(&s->connected, false);
    if (s->audio) {
        tr_audio_stop(s->audio);
        tr_audio_destroy(s->audio);
        s->audio = NULL;
    }
    if (s->input) {
        tr_input_set_portal_session(s->input, NULL);
    }
    pthread_mutex_lock(&s->media_mu);
    tr_capture_t *cap = s->cap;
    s->cap = NULL;
    pthread_mutex_unlock(&s->media_mu);
    if (cap) {
        tr_capture_stop(cap);
        tr_capture_destroy(cap);
    }
    if (s->rtc) {
        tailrtc_destroy(s->rtc);
        s->rtc = NULL;
    }
    if (s->input) {
        tr_input_destroy(s->input);
        s->input = NULL;
    }
    pthread_mutex_lock(&s->media_mu);
    if (atomic_exchange(&s->pacer_active, false)) {
        tailhttp_pacer_session_ended();
    }
    if (s->enc) {
        tr_encoder_destroy(s->enc);
        s->enc = NULL;
    }
    pthread_mutex_unlock(&s->media_mu);
    pthread_mutex_destroy(&s->media_mu);
    free(s);
}
