#include "tailrtc_internal.h"

#include <string.h>

int tailrtc_send_audio_packet(tailrtc_t *rtc,
                              const uint8_t *opus_data,
                              size_t len,
                              uint32_t rtp_ts_48khz)
{
    if (!rtc || !opus_data || len == 0 || len > TAILRTC_AUDIO_MAX_PAYLOAD) {
        return -1;
    }
    if (!atomic_load_explicit(&rtc->connected, memory_order_acquire) ||
        !atomic_load_explicit(&rtc->audio_enabled, memory_order_acquire)) {
        return 0;
    }

    tailrtc_mutex_lock(&rtc->audio_lock);
    uint32_t head = atomic_load_explicit(&rtc->audio_head, memory_order_relaxed);
    uint32_t tail = atomic_load_explicit(&rtc->audio_tail, memory_order_acquire);
    if ((head - tail) >= TAILRTC_AUDIO_RING_SLOTS) {
        tailrtc_mutex_unlock(&rtc->audio_lock);
        return -2;
    }
    tailrtc_audio_slot_t *slot = &rtc->audio_ring[head & TAILRTC_AUDIO_RING_MASK];
    memcpy(slot->data, opus_data, len);
    slot->len = (uint16_t)len;
    slot->rtp_ts = rtp_ts_48khz;
    atomic_store_explicit(&rtc->audio_head, head + 1u, memory_order_release);
    tailrtc_mutex_unlock(&rtc->audio_lock);

    tailrtc_wake_io_thread(rtc);
    return 0;
}

typedef struct slab_emit_ctx_s {
    tailrtc_t *rtc;
    uint32_t cur_idx;
    uint8_t hdr_len;
    uint8_t twcc_offset;
    uint64_t enqueue_ms;
    uint64_t pkts_added;
    int emit_failed;
} slab_emit_ctx_t;

static uint8_t *slab_acquire_cb(void *vctx, size_t *out_cap)
{
    slab_emit_ctx_t *ctx = (slab_emit_ctx_t *)vctx;
    uint8_t *buf = tailrtc_slab_acquire_write(&ctx->rtc->tx_slab, &ctx->cur_idx);
    if (!buf) {
        ctx->emit_failed = 1;
        *out_cap = 0;
        return NULL;
    }
    *out_cap = TAILRTC_SLAB_SLOT_SIZE - 32u; /* leave headroom for SRTP auth tag */
    return buf;
}

static int slab_commit_cb(void *vctx, size_t pkt_len)
{
    slab_emit_ctx_t *ctx = (slab_emit_ctx_t *)vctx;
    if (pkt_len == 0 || pkt_len > TAILRTC_SLAB_SLOT_SIZE - 32u) {
        ctx->emit_failed = 1;
        return -1;
    }

    tailrtc_slab_commit_write_ex(
        &ctx->rtc->tx_slab,
        ctx->cur_idx,
        (uint16_t)pkt_len,
        ctx->hdr_len,
        ctx->twcc_offset,
        ctx->enqueue_ms);
    ctx->pkts_added++;
    if (ctx->pkts_added == 1u || (ctx->pkts_added & 31u) == 0u) {
        tailrtc_wake_io_thread(ctx->rtc);
    }
    return 0;
}

uint32_t tailrtc_video_frame_packet_count(const tailrtc_rtp_sender_t *sender,
                                          const tailrtc_video_frame_t *frame)
{
    if (!sender || !frame || !frame->data || frame->len == 0) {
        return 0u;
    }
    tailrtc_nal_cursor_t cursor = { frame->data, frame->len, 0, frame->is_avcc ? 1 : 0 };
    size_t nal_len = 0;
    if (!tailrtc_nal_next(&cursor, NULL, &nal_len)) {
        return 0u;
    }

    size_t max_pay = tailrtc_rtp_effective_max_payload(sender);
    if (max_pay <= 3u) {
        return UINT32_MAX;
    }

    uint64_t total = 0u;
    int is_h265 = (frame->codec == TAILRTC_CODEC_H265);
    if (frame->is_keyframe) {
        if (is_h265) {
            if (frame->vps && frame->vps_len > 0 &&
                frame->sps && frame->sps_len > 0 &&
                frame->pps && frame->pps_len > 0) {
                size_t ap_len = 2u + (2u + frame->vps_len) + (2u + frame->sps_len) + (2u + frame->pps_len);
                total += (ap_len <= max_pay && frame->vps_len >= 2u &&
                          frame->sps_len >= 2u && frame->pps_len >= 2u) ? 1u : 3u;
            }
        } else {
            if (frame->sps && frame->sps_len > 0 &&
                frame->pps && frame->pps_len > 0) {
                size_t stap_len = 1u + 2u + frame->sps_len + 2u + frame->pps_len;
                total += (stap_len <= max_pay) ? 1u : 2u;
            }
        }
    }

    do {
        if (nal_len <= max_pay) {
            total += 1u;
        } else if (is_h265) {
            if (nal_len <= 2u) {
                total += 1u;
            } else {
                size_t max_frag = max_pay - 3u;
                size_t pay = nal_len - 2u;
                total += (uint64_t)((pay + max_frag - 1u) / max_frag);
            }
        } else {
            size_t max_frag = max_pay - 2u;
            size_t pay = nal_len - 1u;
            total += (uint64_t)((pay + max_frag - 1u) / max_frag);
        }
    } while (tailrtc_nal_next(&cursor, NULL, &nal_len));

    return (total > UINT32_MAX) ? UINT32_MAX : (uint32_t)total;
}

int tailrtc_send_video_frame_ex(tailrtc_t *rtc, const tailrtc_video_frame_t *frame)
{
    if (!rtc || !frame || !frame->data || frame->len == 0) {
        return -1;
    }
    if (!atomic_load_explicit(&rtc->connected, memory_order_acquire) ||
        !atomic_load_explicit(&rtc->video_enabled, memory_order_acquire)) {
        return 0;
    }
    if (!atomic_load_explicit(&rtc->srtp, memory_order_acquire)) {
        return 0;
    }

    slab_emit_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.rtc = rtc;
    ctx.enqueue_ms = tailrtc_now_ms();

    tailrtc_mutex_lock(&rtc->send_lock);
    uint32_t need_pkts = tailrtc_video_frame_packet_count(&rtc->rtp_sender, frame);
    uint32_t used_slots = tailrtc_slab_used(&rtc->tx_slab);
    uint32_t free_slots = (used_slots < TAILRTC_SLAB_SLOTS) ? (TAILRTC_SLAB_SLOTS - used_slots) : 0u;
    if (need_pkts > free_slots) {
        tailrtc_mutex_unlock(&rtc->send_lock);
        atomic_fetch_add_explicit(&rtc->tx_slab.drops, 1u, memory_order_relaxed);
        if (need_pkts > TAILRTC_SLAB_SLOTS) {
            atomic_store_explicit(&rtc->slab_oversized_stepdown, 1, memory_order_release);
        }
        atomic_store_explicit(&rtc->slab_kf_pending, 1, memory_order_release);
        tailrtc_wake_io_thread(rtc);
        return -1;
    }
    ctx.hdr_len = (uint8_t)tailrtc_rtp_sender_header_len(&rtc->rtp_sender);
    ctx.twcc_offset = tailrtc_rtp_sender_twcc_offset(&rtc->rtp_sender);

    if (frame->is_keyframe) {
        atomic_store_explicit(&rtc->slab_kf_pending, 0, memory_order_release);
    }

    int pkts;
    if (frame->codec == TAILRTC_CODEC_H265) {
        pkts = tailrtc_h265_packetize_frame(
            &rtc->rtp_sender,
            frame->data, frame->len,
            frame->is_avcc,
            frame->rtp_timestamp_90khz,
            frame->is_keyframe,
            frame->vps, frame->vps_len,
            frame->sps, frame->sps_len,
            frame->pps, frame->pps_len,
            slab_acquire_cb,
            slab_commit_cb,
            &ctx);
    } else {
        pkts = tailrtc_h264_packetize_frame(
            &rtc->rtp_sender,
            frame->data, frame->len,
            frame->is_avcc,
            frame->rtp_timestamp_90khz,
            frame->is_keyframe,
            frame->sps, frame->sps_len,
            frame->pps, frame->pps_len,
            slab_acquire_cb,
            slab_commit_cb,
            &ctx);
    }
    if (pkts > 0) {
        rtc->rtp_sender.last_rtp_mono_ms = ctx.enqueue_ms;
    }
    tailrtc_mutex_unlock(&rtc->send_lock);

    if (ctx.pkts_added > 0) {
        if (pkts > 0) {
            tailrtc_mutex_lock(&rtc->stats_lock);
            rtc->frames_sent++;
            if (frame->is_keyframe) {
                rtc->keyframes_sent++;
            }
            tailrtc_mutex_unlock(&rtc->stats_lock);
        }
        tailrtc_wake_io_thread(rtc);
    }

    if (pkts < 0 && ctx.emit_failed) {
        atomic_store_explicit(&rtc->slab_kf_pending, 1, memory_order_release);
        tailrtc_wake_io_thread(rtc);
    }

    return pkts;
}

static int send_datachannel_impl(tailrtc_t *rtc, const uint8_t *data, size_t len, bool is_binary)
{
    if (!rtc || !rtc->sctp || (!data && len > 0)) {
        return -1;
    }
    uint32_t effective_max = atomic_load_explicit(&rtc->peer_max_dc_msg_size, memory_order_acquire);
    if (effective_max == 0u || effective_max > TAILRTC_SCTP_MAX_MSG_SIZE) {
        effective_max = TAILRTC_SCTP_MAX_MSG_SIZE;
    }
    if (len > effective_max) {
        return -1;
    }
    if (!atomic_load_explicit(&rtc->connected, memory_order_acquire)) {
        return -2;
    }
    int rc = is_binary
        ? tailrtc_sctp_enqueue_binary(rtc->sctp, data, len)
        : tailrtc_sctp_enqueue_text(rtc->sctp, (const char *)data, len);
    if (rc == 0) {
        tailrtc_wake_io_thread(rtc);
    }
    return rc;
}

int tailrtc_send_datachannel(tailrtc_t *rtc, const char *utf8, size_t len)
{
    return send_datachannel_impl(rtc, (const uint8_t *)utf8, len, false);
}

int tailrtc_send_datachannel_binary(tailrtc_t *rtc, const uint8_t *data, size_t len)
{
    return send_datachannel_impl(rtc, data, len, true);
}
