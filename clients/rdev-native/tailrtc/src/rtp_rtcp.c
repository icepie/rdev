#include "tailrtc_internal.h"

#include <string.h>

#define RTP_HDR_LEN 12u
#define NTP_UNIX_EPOCH_DELTA 2208988800ULL

void tailrtc_rtp_sender_init(tailrtc_rtp_sender_t *sender,
                             uint32_t ssrc,
                             uint8_t pt,
                             uint16_t max_payload)
{
    if (!sender) {
        return;
    }
    memset(sender, 0, sizeof(*sender));
    sender->ssrc = ssrc;
    sender->pt = pt;
    sender->max_payload = max_payload > 256 ? max_payload : 1180u;
    sender->seq = 1u;
}

void tailrtc_rtp_sender_set_playout_delay(tailrtc_rtp_sender_t *sender,
                                          uint8_t ext_id)
{
    if (!sender) {
        return;
    }
    sender->playout_delay_ext_id = (ext_id >= 1u && ext_id <= 14u) ? ext_id : 0u;
}

void tailrtc_rtp_sender_set_playout_delay_bounds(tailrtc_rtp_sender_t *sender,
                                                 unsigned min_10ms,
                                                 unsigned max_10ms)
{
    if (!sender) {
        return;
    }
    unsigned packed = ((min_10ms & 0xFFFu) << 12) | (max_10ms & 0xFFFu);
    atomic_store_explicit(&sender->playout_delay_packed, packed, memory_order_relaxed);
}

void tailrtc_rtp_sender_update_playout_delay(tailrtc_rtp_sender_t *sender,
                                             double rtt_ms)
{
    if (!sender || !(rtt_ms > 0.0)) {
        return;
    }
    unsigned max_10ms = (rtt_ms < 3.0) ? 0u : (rtt_ms < 15.0) ? 2u : (rtt_ms >= 20.0) ? 10u : 0xFFFFu;
    if (max_10ms <= 0xFFFu) {
        tailrtc_rtp_sender_set_playout_delay_bounds(sender, 0u, max_10ms);
    }
}

void tailrtc_rtp_sender_set_twcc(tailrtc_rtp_sender_t *sender,
                                 uint8_t ext_id)
{
    if (!sender) {
        return;
    }
    sender->twcc_ext_id = (ext_id >= 1u && ext_id <= 14u) ? ext_id : 0u;
}

static size_t rtp_ext_len(const tailrtc_rtp_sender_t *sender)
{
    int has_pd = (sender->playout_delay_ext_id >= 1u && sender->playout_delay_ext_id <= 14u);
    int has_twcc = (sender->twcc_ext_id >= 1u && sender->twcc_ext_id <= 14u);
    if (!has_pd && !has_twcc) {
        return 0u;
    }
    size_t body = 0u;
    if (has_pd) {
        body += 4u; /* 1-byte hdr + 3-byte playout-delay */
    }
    if (has_twcc) {
        body += 3u; /* 1-byte hdr + 2-byte TWCC seq */
    }
    /* Pad to 4-byte boundary (RFC 8285) */
    size_t padded = (body + 3u) & ~3u;
    return 4u + padded; /* 4-byte 0xBEDE + length + padded body */
}

size_t tailrtc_rtp_sender_header_len(const tailrtc_rtp_sender_t *sender)
{
    if (!sender) {
        return RTP_HDR_LEN;
    }
    return RTP_HDR_LEN + rtp_ext_len(sender);
}

uint8_t tailrtc_rtp_sender_twcc_offset(const tailrtc_rtp_sender_t *sender)
{
    if (!sender || sender->twcc_ext_id < 1u || sender->twcc_ext_id > 14u) {
        return 0u;
    }
    int has_pd = (sender->playout_delay_ext_id >= 1u && sender->playout_delay_ext_id <= 14u);
    /* 12-byte RTP hdr + 4-byte ext hdr + (optional 4-byte playout-delay) + 1-byte TWCC ext element hdr */
    return (uint8_t)(RTP_HDR_LEN + 4u + (has_pd ? 4u : 0u) + 1u);
}

size_t tailrtc_rtp_effective_max_payload(const tailrtc_rtp_sender_t *sender)
{
    if (!sender) {
        return 0u;
    }
    size_t ext = rtp_ext_len(sender);
    return (size_t)sender->max_payload > ext + 16u
        ? ((size_t)sender->max_payload - ext)
        : (size_t)sender->max_payload;
}

static size_t write_rtp_header(const tailrtc_rtp_sender_t *sender,
                               uint8_t *dst,
                               int marker,
                               uint16_t seq,
                               uint32_t ts)
{
    int has_pd = (sender->playout_delay_ext_id >= 1u && sender->playout_delay_ext_id <= 14u);
    int has_twcc = (sender->twcc_ext_id >= 1u && sender->twcc_ext_id <= 14u);
    int has_ext = has_pd || has_twcc;

    dst[0] = has_ext ? 0x90u : 0x80u; /* V=2, P=0, X=has_ext, CC=0 */
    dst[1] = (uint8_t)((marker ? 0x80u : 0x00u) | (sender->pt & 0x7Fu));
    tailrtc_wr_be16(dst + 2, seq);
    tailrtc_wr_be32(dst + 4, ts);
    tailrtc_wr_be32(dst + 8, sender->ssrc);
    if (!has_ext) {
        return RTP_HDR_LEN;
    }

    size_t ext_total = rtp_ext_len(sender);
    uint16_t ext_words = (uint16_t)((ext_total - 4u) / 4u);
    dst[12] = 0xBEu;
    dst[13] = 0xDEu;
    tailrtc_wr_be16(dst + 14, ext_words);

    size_t pos = 16u;
    if (has_pd) {
        unsigned packed = atomic_load_explicit(&sender->playout_delay_packed, memory_order_relaxed);
        uint16_t min_d = (uint16_t)((packed >> 12) & 0xFFFu);
        uint16_t max_d = (uint16_t)(packed & 0xFFFu);
        dst[pos++] = (uint8_t)((sender->playout_delay_ext_id << 4) | 2u); /* L=2 -> 3 bytes */
        dst[pos++] = (uint8_t)((min_d >> 4) & 0xFFu);
        dst[pos++] = (uint8_t)(((min_d & 0x0Fu) << 4) | ((max_d >> 8) & 0x0Fu));
        dst[pos++] = (uint8_t)(max_d & 0xFFu);
    }
    if (has_twcc) {
        /* RFC 8285 1-byte header extension: transport-wide-cc (2-byte seq, stamped on wire send) */
        dst[pos++] = (uint8_t)((sender->twcc_ext_id << 4) | 1u); /* L=1 -> 2 bytes */
        dst[pos++] = 0x00u;
        dst[pos++] = 0x00u;
    }
    while (pos < RTP_HDR_LEN + ext_total) {
        dst[pos++] = 0x00u; /* 0x00 padding to 32-bit boundary */
    }
    return RTP_HDR_LEN + ext_total;
}

static int emit_single_nal(tailrtc_rtp_sender_t *sender,
                           const uint8_t *nal,
                           size_t nal_len,
                           uint32_t rtp_ts,
                           int marker,
                           tailrtc_rtp_acquire_buf_t acquire_buf,
                           tailrtc_rtp_commit_buf_t commit_buf,
                           void *ctx)
{
    size_t hdr_len = tailrtc_rtp_sender_header_len(sender);
    size_t cap = 0;
    uint8_t *buf = acquire_buf(ctx, &cap);
    if (!buf || cap < hdr_len + nal_len) {
        return -1;
    }
    write_rtp_header(sender, buf, marker, sender->seq++, rtp_ts);
    memcpy(buf + hdr_len, nal, nal_len);
    size_t pkt_len = hdr_len + nal_len;
    if (commit_buf(ctx, pkt_len) != 0) {
        return -1;
    }
    sender->packets_sent++;
    sender->octets_sent += (uint32_t)nal_len;
    sender->last_rtp_ts = rtp_ts;
    return 1;
}

static int emit_stap_a(tailrtc_rtp_sender_t *sender,
                       const uint8_t *sps,
                       size_t sps_len,
                       const uint8_t *pps,
                       size_t pps_len,
                       uint32_t rtp_ts,
                       tailrtc_rtp_acquire_buf_t acquire_buf,
                       tailrtc_rtp_commit_buf_t commit_buf,
                       void *ctx)
{
    size_t max_pay = tailrtc_rtp_effective_max_payload(sender);
    size_t payload_len = 1u + 2u + sps_len + 2u + pps_len;
    if (payload_len > max_pay) {
        int n1 = emit_single_nal(sender, sps, sps_len, rtp_ts, 0, acquire_buf, commit_buf, ctx);
        if (n1 < 0) return -1;
        int n2 = emit_single_nal(sender, pps, pps_len, rtp_ts, 0, acquire_buf, commit_buf, ctx);
        if (n2 < 0) return -1;
        return n1 + n2;
    }

    size_t hdr_len = tailrtc_rtp_sender_header_len(sender);
    size_t cap = 0;
    uint8_t *buf = acquire_buf(ctx, &cap);
    if (!buf || cap < hdr_len + payload_len) {
        return -1;
    }
    write_rtp_header(sender, buf, 0, sender->seq++, rtp_ts);

    uint8_t sps_nri = (uint8_t)(sps[0] & 0x60u);
    uint8_t pps_nri = (uint8_t)(pps[0] & 0x60u);
    uint8_t nri = sps_nri > pps_nri ? sps_nri : pps_nri;
    uint8_t *p = buf + hdr_len;
    *p++ = (uint8_t)(nri | 24u);
    tailrtc_wr_be16(p, (uint16_t)sps_len);
    p += 2;
    memcpy(p, sps, sps_len);
    p += sps_len;
    tailrtc_wr_be16(p, (uint16_t)pps_len);
    p += 2;
    memcpy(p, pps, pps_len);

    if (commit_buf(ctx, hdr_len + payload_len) != 0) {
        return -1;
    }
    sender->packets_sent++;
    sender->octets_sent += (uint32_t)payload_len;
    sender->last_rtp_ts = rtp_ts;
    return 1;
}

/* ---- RFC 7798 HEVC (H.265) AP (Type=48) ---- */
static int emit_hevc_ap(tailrtc_rtp_sender_t *sender,
                        const uint8_t *vps,
                        size_t vps_len,
                        const uint8_t *sps,
                        size_t sps_len,
                        const uint8_t *pps,
                        size_t pps_len,
                        uint32_t rtp_ts,
                        tailrtc_rtp_acquire_buf_t acquire_buf,
                        tailrtc_rtp_commit_buf_t commit_buf,
                        void *ctx)
{
    size_t max_pay = tailrtc_rtp_effective_max_payload(sender);
    size_t payload_len = 2u + (2u + vps_len) + (2u + sps_len) + (2u + pps_len);
    if (payload_len > max_pay || vps_len < 2u || sps_len < 2u || pps_len < 2u) {
        int n1 = emit_single_nal(sender, vps, vps_len, rtp_ts, 0, acquire_buf, commit_buf, ctx);
        if (n1 < 0) return -1;
        int n2 = emit_single_nal(sender, sps, sps_len, rtp_ts, 0, acquire_buf, commit_buf, ctx);
        if (n2 < 0) return -1;
        int n3 = emit_single_nal(sender, pps, pps_len, rtp_ts, 0, acquire_buf, commit_buf, ctx);
        if (n3 < 0) return -1;
        return n1 + n2 + n3;
    }

    size_t hdr_len = tailrtc_rtp_sender_header_len(sender);
    size_t cap = 0;
    uint8_t *buf = acquire_buf(ctx, &cap);
    if (!buf || cap < hdr_len + payload_len) {
        return -1;
    }
    write_rtp_header(sender, buf, 0, sender->seq++, rtp_ts);

    uint8_t f_bit = (uint8_t)((vps[0] | sps[0] | pps[0]) & 0x80u);
    uint8_t t0 = (uint8_t)(vps[1] & 0x07u);
    uint8_t t1 = (uint8_t)(sps[1] & 0x07u);
    uint8_t t2 = (uint8_t)(pps[1] & 0x07u);
    uint8_t min_tid = t0 < t1 ? t0 : t1;
    if (t2 < min_tid) min_tid = t2;
    if (min_tid == 0u) min_tid = 1u;

    uint8_t *p = buf + hdr_len;
    *p++ = (uint8_t)(f_bit | (48u << 1)); /* Type=48 (AP), LayerId=0 */
    *p++ = min_tid;

    tailrtc_wr_be16(p, (uint16_t)vps_len);
    p += 2;
    memcpy(p, vps, vps_len);
    p += vps_len;

    tailrtc_wr_be16(p, (uint16_t)sps_len);
    p += 2;
    memcpy(p, sps, sps_len);
    p += sps_len;

    tailrtc_wr_be16(p, (uint16_t)pps_len);
    p += 2;
    memcpy(p, pps, pps_len);

    if (commit_buf(ctx, hdr_len + payload_len) != 0) {
        return -1;
    }
    sender->packets_sent++;
    sender->octets_sent += (uint32_t)payload_len;
    sender->last_rtp_ts = rtp_ts;
    return 1;
}

static int emit_fu_fragments(tailrtc_rtp_sender_t *sender,
                             const uint8_t *nal,
                             size_t nal_len,
                             uint32_t rtp_ts,
                             int is_last_nal,
                             int is_h265,
                             tailrtc_rtp_acquire_buf_t acquire_buf,
                             tailrtc_rtp_commit_buf_t commit_buf,
                             void *ctx)
{
    uint8_t fu_prefix[2];
    size_t fu_prefix_len;
    size_t nal_hdr_len;
    uint8_t fu_type;

    if (is_h265) {
        if (nal_len <= 2u) {
            return emit_single_nal(sender, nal, nal_len, rtp_ts, is_last_nal,
                                   acquire_buf, commit_buf, ctx);
        }
        fu_prefix[0] = (uint8_t)((nal[0] & 0x81u) | (49u << 1)); /* F | Type=49 | LayerId_hi */
        fu_prefix[1] = nal[1];                                   /* LayerId_lo | TID */
        fu_prefix_len = 2u;
        nal_hdr_len = 2u;
        fu_type = (uint8_t)((nal[0] >> 1) & 0x3Fu);
    } else {
        fu_prefix[0] = (uint8_t)((nal[0] & 0xE0u) | 28u); /* F | NRI | Type=28 (FU-A) */
        fu_prefix_len = 1u;
        nal_hdr_len = 1u;
        fu_type = (uint8_t)(nal[0] & 0x1Fu);
    }

    size_t fu_hdr_len = fu_prefix_len + 1u;
    size_t hdr_len = tailrtc_rtp_sender_header_len(sender);
    size_t max_frag = tailrtc_rtp_effective_max_payload(sender) - fu_hdr_len;
    size_t offset = nal_hdr_len;
    int pkts = 0;

    while (offset < nal_len) {
        size_t rem = nal_len - offset;
        size_t chunk = rem > max_frag ? max_frag : rem;
        int is_first = (offset == nal_hdr_len);
        int is_end = (offset + chunk == nal_len);
        int marker = (is_last_nal && is_end) ? 1 : 0;

        size_t cap = 0;
        uint8_t *buf = acquire_buf(ctx, &cap);
        if (!buf || cap < hdr_len + fu_hdr_len + chunk) {
            return -1;
        }
        write_rtp_header(sender, buf, marker, sender->seq++, rtp_ts);

        uint8_t fu_hdr = fu_type;
        if (is_first) fu_hdr |= 0x80u; /* S bit */
        if (is_end)   fu_hdr |= 0x40u; /* E bit */

        memcpy(buf + hdr_len, fu_prefix, fu_prefix_len);
        buf[hdr_len + fu_prefix_len] = fu_hdr;
        memcpy(buf + hdr_len + fu_hdr_len, nal + offset, chunk);

        size_t payload_len = fu_hdr_len + chunk;
        if (commit_buf(ctx, hdr_len + payload_len) != 0) {
            return -1;
        }
        sender->packets_sent++;
        sender->octets_sent += (uint32_t)payload_len;
        sender->last_rtp_ts = rtp_ts;
        offset += chunk;
        pkts++;
    }
    return pkts;
}

int tailrtc_nal_next(tailrtc_nal_cursor_t *cur, const uint8_t **out_ptr, size_t *out_len)
{
    if (!cur || !out_len) {
        return 0;
    }
    if (cur->is_avcc) {
        if (cur->off + 4u > cur->len) {
            return 0;
        }
        uint32_t nlen = tailrtc_rd_be32(cur->buf + cur->off);
        cur->off += 4u;
        if (nlen == 0u || (size_t)nlen > cur->len - cur->off) {
            cur->off = cur->len;
            return 0;
        }
        if (out_ptr) {
            *out_ptr = cur->buf + cur->off;
        }
        *out_len = (size_t)nlen;
        cur->off += (size_t)nlen;
        return 1;
    }

    /* Annex B: scan for 00 00 00 01 or 00 00 01 start codes */
    const uint8_t *buf = cur->buf;
    size_t len = cur->len;
    size_t i = cur->off;

    while (i + 3u <= len) {
        size_t sc_len = 0;
        if (i + 4u <= len && buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 0 && buf[i + 3] == 1) {
            sc_len = 4;
        } else if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) {
            sc_len = 3;
        } else {
            i++;
            continue;
        }
        size_t nal_start = i + sc_len;
        size_t j = nal_start;
        while (j + 3u <= len) {
            if ((j + 4u <= len && buf[j] == 0 && buf[j + 1] == 0 && buf[j + 2] == 0 && buf[j + 3] == 1) ||
                (buf[j] == 0 && buf[j + 1] == 0 && buf[j + 2] == 1)) {
                break;
            }
            j++;
        }
        size_t nal_end = (j + 3u <= len) ? j : len;
        cur->off = nal_end;
        if (nal_end > nal_start) {
            if (out_ptr) {
                *out_ptr = buf + nal_start;
            }
            *out_len = nal_end - nal_start;
            return 1;
        }
        i = nal_end;
    }
    cur->off = len;
    return 0;
}

static int packetize_nal_stream(tailrtc_rtp_sender_t *sender,
                                tailrtc_nal_cursor_t *cursor,
                                const uint8_t *cur_ptr,
                                size_t cur_len,
                                uint32_t rtp_ts,
                                int is_h265,
                                tailrtc_rtp_acquire_buf_t acquire_buf,
                                tailrtc_rtp_commit_buf_t commit_buf,
                                void *ctx)
{
    size_t max_pay = tailrtc_rtp_effective_max_payload(sender);
    int total_pkts = 0;
    for (;;) {
        const uint8_t *next_ptr = NULL;
        size_t next_len = 0;
        int has_next = tailrtc_nal_next(cursor, &next_ptr, &next_len);
        int is_last = !has_next;
        int n;
        if (cur_len <= max_pay) {
            n = emit_single_nal(sender, cur_ptr, cur_len, rtp_ts, is_last,
                                acquire_buf, commit_buf, ctx);
        } else {
            n = emit_fu_fragments(sender, cur_ptr, cur_len, rtp_ts, is_last, is_h265,
                                  acquire_buf, commit_buf, ctx);
        }
        if (n < 0) return -1;
        total_pkts += n;
        if (!has_next) {
            break;
        }
        cur_ptr = next_ptr;
        cur_len = next_len;
    }
    return total_pkts;
}

int tailrtc_h264_packetize_frame(tailrtc_rtp_sender_t *sender,
                                 const uint8_t *frame,
                                 size_t frame_len,
                                 int is_avcc,
                                 uint32_t rtp_ts,
                                 int is_keyframe,
                                 const uint8_t *sps,
                                 size_t sps_len,
                                 const uint8_t *pps,
                                 size_t pps_len,
                                 tailrtc_rtp_acquire_buf_t acquire_buf,
                                 tailrtc_rtp_commit_buf_t commit_buf,
                                 void *ctx)
{
    if (!sender || !frame || frame_len == 0 || !acquire_buf || !commit_buf) {
        return -1;
    }

    tailrtc_nal_cursor_t cursor = { frame, frame_len, 0, is_avcc ? 1 : 0 };
    const uint8_t *cur_ptr = NULL;
    size_t cur_len = 0;
    if (!tailrtc_nal_next(&cursor, &cur_ptr, &cur_len)) {
        return 0;
    }

    int total_pkts = 0;
    if (is_keyframe && sps && sps_len > 0 && pps && pps_len > 0) {
        int n = emit_stap_a(sender, sps, sps_len, pps, pps_len, rtp_ts,
                            acquire_buf, commit_buf, ctx);
        if (n < 0) return -1;
        total_pkts += n;
    }

    int n = packetize_nal_stream(sender, &cursor, cur_ptr, cur_len, rtp_ts, 0,
                                 acquire_buf, commit_buf, ctx);
    return (n < 0) ? -1 : (total_pkts + n);
}

int tailrtc_h265_packetize_frame(tailrtc_rtp_sender_t *sender,
                                 const uint8_t *frame,
                                 size_t frame_len,
                                 int is_avcc,
                                 uint32_t rtp_ts,
                                 int is_keyframe,
                                 const uint8_t *vps,
                                 size_t vps_len,
                                 const uint8_t *sps,
                                 size_t sps_len,
                                 const uint8_t *pps,
                                 size_t pps_len,
                                 tailrtc_rtp_acquire_buf_t acquire_buf,
                                 tailrtc_rtp_commit_buf_t commit_buf,
                                 void *ctx)
{
    if (!sender || !frame || frame_len == 0 || !acquire_buf || !commit_buf) {
        return -1;
    }

    tailrtc_nal_cursor_t cursor = { frame, frame_len, 0, is_avcc ? 1 : 0 };
    const uint8_t *cur_ptr = NULL;
    size_t cur_len = 0;
    if (!tailrtc_nal_next(&cursor, &cur_ptr, &cur_len)) {
        return 0;
    }

    int total_pkts = 0;
    if (is_keyframe && vps && vps_len > 0 && sps && sps_len > 0 && pps && pps_len > 0) {
        int n = emit_hevc_ap(sender, vps, vps_len, sps, sps_len, pps, pps_len, rtp_ts,
                             acquire_buf, commit_buf, ctx);
        if (n < 0) return -1;
        total_pkts += n;
    }

    int n = packetize_nal_stream(sender, &cursor, cur_ptr, cur_len, rtp_ts, 1,
                                 acquire_buf, commit_buf, ctx);
    return (n < 0) ? -1 : (total_pkts + n);
}

int tailrtc_rtp_build_rtx_packet(const uint8_t *orig_pkt,
                                 size_t orig_hdr_len,
                                 size_t orig_payload_len,
                                 uint8_t rtx_pt,
                                 uint32_t rtx_ssrc,
                                 uint16_t rtx_seq,
                                 uint8_t twcc_offset,
                                 uint16_t twcc_seq,
                                 uint8_t *out_buf,
                                 size_t out_cap)
{
    if (!orig_pkt || !out_buf || orig_hdr_len < RTP_HDR_LEN ||
        orig_hdr_len + 2u + orig_payload_len > out_cap) {
        return -1;
    }
    uint16_t orig_seq = tailrtc_rd_be16(orig_pkt + 2);
    memcpy(out_buf, orig_pkt, orig_hdr_len);
    out_buf[1] = (uint8_t)((orig_pkt[1] & 0x80u) | (rtx_pt & 0x7Fu));
    tailrtc_wr_be16(out_buf + 2, rtx_seq);
    tailrtc_wr_be32(out_buf + 8, rtx_ssrc);
    if (twcc_offset >= RTP_HDR_LEN + 4u && (size_t)twcc_offset + 2u <= orig_hdr_len) {
        tailrtc_wr_be16(out_buf + twcc_offset, twcc_seq);
    }
    tailrtc_wr_be16(out_buf + orig_hdr_len, orig_seq);
    if (orig_payload_len > 0) {
        memcpy(out_buf + orig_hdr_len + 2u, orig_pkt + orig_hdr_len, orig_payload_len);
    }
    return (int)(orig_hdr_len + 2u + orig_payload_len);
}

int tailrtc_rtcp_build_sr_clock(const tailrtc_rtp_sender_t *sender,
                                uint32_t clock_rate_hz,
                                uint64_t now_us_unix,
                                uint64_t now_ms_mono,
                                uint8_t *out_buf,
                                size_t out_cap)
{
    if (!sender || !out_buf || out_cap < 28 || clock_rate_hz == 0) {
        return -1;
    }
    uint64_t sec = (now_us_unix / 1000000ULL) + NTP_UNIX_EPOCH_DELTA;
    uint64_t usec = now_us_unix % 1000000ULL;
    uint32_t ntp_msw = (uint32_t)sec;
    uint32_t ntp_lsw = (uint32_t)((usec << 32) / 1000000ULL);
    uint32_t sr_rtp_ts = sender->last_rtp_ts;
    if (sender->last_rtp_mono_ms > 0 && now_ms_mono > sender->last_rtp_mono_ms) {
        sr_rtp_ts += (uint32_t)(((now_ms_mono - sender->last_rtp_mono_ms) * (uint64_t)clock_rate_hz) / 1000ULL);
    }

    out_buf[0] = 0x80u; /* V=2, P=0, RC=0 */
    out_buf[1] = 200u;  /* PT=SR */
    tailrtc_wr_be16(out_buf + 2, 6u); /* length in 32-bit words minus 1 (28/4 - 1 = 6) */
    tailrtc_wr_be32(out_buf + 4, sender->ssrc);
    tailrtc_wr_be32(out_buf + 8, ntp_msw);
    tailrtc_wr_be32(out_buf + 12, ntp_lsw);
    tailrtc_wr_be32(out_buf + 16, sr_rtp_ts);
    tailrtc_wr_be32(out_buf + 20, sender->packets_sent);
    tailrtc_wr_be32(out_buf + 24, sender->octets_sent);
    return 28;
}

int tailrtc_rtcp_build_sr(const tailrtc_rtp_sender_t *sender,
                          uint64_t now_us_unix,
                          uint64_t now_ms_mono,
                          uint8_t *out_buf,
                          size_t out_cap)
{
    return tailrtc_rtcp_build_sr_clock(sender, 90000u, now_us_unix, now_ms_mono, out_buf, out_cap);
}

void tailrtc_rtcp_parse_compound(const uint8_t *pkt,
                                 size_t len,
                                 uint32_t local_ssrc,
                                 uint64_t now_us_unix,
                                 tailrtc_rtcp_fir_state_t *fir_state,
                                 tailrtc_rtcp_events_t *out_events)
{
    if (!out_events) {
        return;
    }
    memset(out_events, 0, sizeof(*out_events));
    if (!pkt || len < 8) {
        return;
    }

    size_t off = 0;
    while (off + 4 <= len) {
        uint8_t v = (uint8_t)(pkt[off] >> 6);
        uint8_t fmt_rc = (uint8_t)(pkt[off] & 0x1Fu);
        uint8_t pt = pkt[off + 1];
        uint16_t words = tailrtc_rd_be16(pkt + off + 2);
        size_t pkt_bytes = ((size_t)words + 1u) * 4u;
        if (v != 2u || pkt_bytes > len - off) {
            break;
        }

        if (pt == 201u && pkt_bytes >= 8u) {
            /* RTCP Receiver Report */
            out_events->got_rr = 1;
            size_t rb_off = off + 8u;
            for (uint8_t i = 0; i < fmt_rc && rb_off + 24u <= off + pkt_bytes; i++, rb_off += 24u) {
                uint32_t rb_ssrc = tailrtc_rd_be32(pkt + rb_off);
                if (rb_ssrc == local_ssrc) {
                    uint32_t lsr = tailrtc_rd_be32(pkt + rb_off + 16u);
                    uint32_t dlsr = tailrtc_rd_be32(pkt + rb_off + 20u);
                    if (lsr != 0u) {
                        uint64_t sec = (now_us_unix / 1000000ULL) + NTP_UNIX_EPOCH_DELTA;
                        uint64_t usec = now_us_unix % 1000000ULL;
                        uint32_t now_ntp_mid = (uint32_t)(((sec & 0xFFFFu) << 16) |
                                                          (((usec << 16) / 1000000ULL) & 0xFFFFu));
                        uint32_t rtt_fixed = now_ntp_mid - lsr - dlsr;
                        if (rtt_fixed < 0x80000000u) {
                            out_events->rtt_ms = ((double)rtt_fixed / 65536.0) * 1000.0;
                        }
                    }
                }
            }
        } else if (pt == 205u && pkt_bytes >= 12u) {
            /* Transport-Layer Feedback: FMT=1 (Generic NACK), FMT=15 (TWCC) */
            if (fmt_rc == 1u && pkt_bytes >= 16u) {
                uint32_t media_ssrc = tailrtc_rd_be32(pkt + off + 8u);
                if (media_ssrc == local_ssrc) {
                    out_events->got_nack = 1;
                    for (size_t fci = off + 12u; fci + 4u <= off + pkt_bytes; fci += 4u) {
                        uint16_t pid = tailrtc_rd_be16(pkt + fci);
                        uint16_t blp = tailrtc_rd_be16(pkt + fci + 2u);
                        if (out_events->nack_seq_count < TAILRTC_MAX_NACK_SEQS) {
                            out_events->nack_seqs[out_events->nack_seq_count++] = pid;
                        }
                        for (uint16_t bit = 0; bit < 16u; bit++) {
                            if ((blp & (uint16_t)(1u << bit)) != 0u &&
                                out_events->nack_seq_count < TAILRTC_MAX_NACK_SEQS) {
                                out_events->nack_seqs[out_events->nack_seq_count++] = (uint16_t)(pid + 1u + bit);
                            }
                        }
                    }
                }
            } else if (fmt_rc == 15u && pkt_bytes >= 20u) {
                out_events->got_twcc = 1;
                out_events->twcc_pkt = pkt + off;
                out_events->twcc_len = pkt_bytes;
            }
        } else if (pt == 206u && pkt_bytes >= 12u) {
            /* Payload-Specific Feedback: FMT=1 (PLI), FMT=4 (FIR) */
            if (fmt_rc == 1u) {
                uint32_t media_ssrc = tailrtc_rd_be32(pkt + off + 8u);
                if (media_ssrc == local_ssrc) {
                    out_events->got_pli = 1;
                }
            } else if (fmt_rc == 4u && pkt_bytes >= 20u) {
                for (size_t fci = off + 12u; fci + 8u <= off + pkt_bytes; fci += 8u) {
                    uint32_t fci_ssrc = tailrtc_rd_be32(pkt + fci);
                    if (fci_ssrc == local_ssrc) {
                        uint8_t fir_seq = pkt[fci + 4u];
                        if (!fir_state || !fir_state->has_seq || fir_seq != fir_state->last_seq) {
                            out_events->got_fir = 1;
                            if (fir_state) {
                                fir_state->has_seq = 1;
                                fir_state->last_seq = fir_seq;
                            }
                        }
                    }
                }
            }
        }

        off += pkt_bytes;
    }
}
