#include "tailrtc_internal.h"
#include "test_common.h"

#include <math.h>
#include <string.h>

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/* Helper to build a valid RTCP TWCC feedback packet (PT=205, FMT=15) using run-length chunk
 * with small deltas (1 byte each) or 2-bit status vector chunk for mixed received/lost. */
static size_t build_twcc_rl_small(uint8_t *buf,
                                  uint16_t base_seq,
                                  uint16_t count,
                                  uint32_t ref_time_64ms,
                                  uint8_t fb_cnt,
                                  const uint8_t *deltas_250us)
{
    size_t pos = 0;
    buf[pos++] = 0x8Fu; /* V=2, P=0, FMT=15 */
    buf[pos++] = 205u;  /* PT=RTPFB */
    pos += 2;           /* length filled at end */
    wr_be32(buf + pos, 0x11111111u); pos += 4;
    wr_be32(buf + pos, 0x22222222u); pos += 4;
    wr_be16(buf + pos, base_seq);    pos += 2;
    wr_be16(buf + pos, count);       pos += 2;
    buf[pos++] = (uint8_t)((ref_time_64ms >> 16) & 0xFFu);
    buf[pos++] = (uint8_t)((ref_time_64ms >> 8) & 0xFFu);
    buf[pos++] = (uint8_t)(ref_time_64ms & 0xFFu);
    buf[pos++] = fb_cnt;

    /* Run-length chunk: bit15=0, sym=1 (small delta), run=count */
    uint16_t chunk = (uint16_t)((1u << 13) | (count & 0x1FFFu));
    wr_be16(buf + pos, chunk); pos += 2;

    for (uint16_t i = 0; i < count; i++) {
        buf[pos++] = deltas_250us[i];
    }
    while ((pos & 3u) != 0u) {
        buf[pos++] = 0u;
    }
    wr_be16(buf + 2, (uint16_t)((pos / 4u) - 1u));
    return pos;
}

static void test_twcc_malformed_and_truncated(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);
    uint32_t out_bps = 0;

    CHECK(tailrtc_bwe_on_twcc_feedback(NULL, NULL, 0, 1000, &out_bps) < 0);
    uint8_t short_pkt[16] = {0x8F, 205, 0, 3};
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, short_pkt, sizeof(short_pkt), 1000, &out_bps) < 0);

    /* Wrong FMT */
    uint8_t wrong_fmt[24];
    memset(wrong_fmt, 0, sizeof(wrong_fmt));
    wrong_fmt[0] = 0x81u;
    wrong_fmt[1] = 205u;
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, wrong_fmt, sizeof(wrong_fmt), 1000, &out_bps) < 0);

    /* Zero packet status count */
    uint8_t zero_cnt[24];
    memset(zero_cnt, 0, sizeof(zero_cnt));
    zero_cnt[0] = 0x8Fu;
    zero_cnt[1] = 205u;
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, zero_cnt, sizeof(zero_cnt), 1000, &out_bps) < 0);

    /* Truncated deltas (chunk says 10 small deltas, only 2 bytes follow) */
    uint8_t trunc_delta[24];
    memset(trunc_delta, 0, sizeof(trunc_delta));
    trunc_delta[0] = 0x8Fu;
    trunc_delta[1] = 205u;
    wr_be16(trunc_delta + 14, 10u);
    wr_be16(trunc_delta + 20, (uint16_t)((1u << 13) | 10u));
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, trunc_delta, sizeof(trunc_delta), 1000, &out_bps) < 0);

    /* Invalid padding byte > payload length */
    uint8_t bad_pad[24];
    memset(bad_pad, 0, sizeof(bad_pad));
    bad_pad[0] = 0xAFu; /* V=2, P=1, FMT=15 */
    bad_pad[1] = 205u;
    wr_be16(bad_pad + 14, 1u);
    bad_pad[23] = 200u; /* invalid pad len */
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, bad_pad, sizeof(bad_pad), 1000, &out_bps) < 0);
}

static void test_trendline_overuse_and_recovery(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 20000000u);
    uint32_t start_bps = bwe.target_bps;
    CHECK(start_bps >= 3000000u);

    uint16_t seq = 1u;
    int64_t send_us = 1000000LL;
    int64_t recv_us = 1020000LL;
    uint8_t fb_cnt = 0;

    /* Phase 1: Clean 10 Mbps delivery (no queuing delay) -> bitrate should ramp UP */
    for (int round = 0; round < 20; round++) {
        uint8_t deltas[10];
        uint16_t base = seq;
        uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
        int64_t ref_us = (int64_t)ref_64ms * 64000LL;
        int64_t prev_r = ref_us;

        for (int i = 0; i < 10; i++) {
            tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1200u, 0);
            int64_t d = (recv_us - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[i] = (uint8_t)d;
            prev_r += d * 250LL;
            send_us += 1000LL; /* 1 ms spacing -> ~9.6 Mbps */
            recv_us += 1000LL; /* 0 ms delay growth */
        }
        send_us += 20000LL; /* next burst 20 ms later */
        recv_us += 20000LL;

        uint8_t pkt[256];
        size_t plen = build_twcc_rl_small(pkt, base, 10, ref_64ms, fb_cnt++, deltas);
        uint32_t new_bps = 0;
        int rc = tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &new_bps);
        CHECK(rc >= 0);
    }
    uint32_t p1_bps = bwe.target_bps;
    CHECK(p1_bps > start_bps);

    /* Phase 2: Bottleneck drops to ~1.5 Mbps -> queuing delay grows by +6 ms per burst -> OVERUSE */
    for (int round = 0; round < 35; round++) {
        uint8_t deltas[4];
        uint16_t base = seq;
        uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
        int64_t ref_us = (int64_t)ref_64ms * 64000LL;
        int64_t prev_r = ref_us;

        for (int i = 0; i < 4; i++) {
            tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1200u, 0);
            int64_t d = (recv_us - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[i] = (uint8_t)d;
            prev_r += d * 250LL;
            send_us += 1000LL;
            recv_us += 4000LL; /* +3 ms queuing delay per packet */
        }
        send_us += 25000LL;
        recv_us += 25000LL;

        uint8_t pkt[256];
        size_t plen = build_twcc_rl_small(pkt, base, 4, ref_64ms, fb_cnt++, deltas);
        uint32_t new_bps = 0;
        int rc = tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &new_bps);
        CHECK(rc >= 0);
    }
    uint32_t p2_bps = bwe.target_bps;
    CHECK(p2_bps < p1_bps * 0.7);
    CHECK(p2_bps < 2200000u);

    /* Phase 3: Link recovers (0 ms delay growth) -> bitrate should ramp back UP */
    for (int round = 0; round < 60; round++) {
        uint8_t deltas[6];
        uint16_t base = seq;
        uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
        int64_t ref_us = (int64_t)ref_64ms * 64000LL;
        int64_t prev_r = ref_us;

        for (int i = 0; i < 6; i++) {
            tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1200u, 0);
            int64_t d = (recv_us - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[i] = (uint8_t)d;
            prev_r += d * 250LL;
            send_us += 1000LL;
            recv_us += 1000LL;
        }
        send_us += 30000LL;
        recv_us += 30000LL;

        uint8_t pkt[256];
        size_t plen = build_twcc_rl_small(pkt, base, 6, ref_64ms, fb_cnt++, deltas);
        uint32_t new_bps = 0;
        int rc = tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &new_bps);
        CHECK(rc >= 0);
    }
    uint32_t p3_bps = bwe.target_bps;
    CHECK(p3_bps > p2_bps * 1.4);
}

static void test_twcc_status_vector_and_loss(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 10000000u);
    uint32_t init_bps = bwe.target_bps;

    /* Send 28 packets, mark 14 lost (50% loss) via 1-bit status vector chunks (0xAAAA pattern) */
    uint16_t seq = 100u;
    int64_t t = 5000000LL;
    for (int i = 0; i < 28; i++) {
        tailrtc_bwe_on_packet_sent(&bwe, (uint16_t)(seq + i), t + (int64_t)i * 2000LL, 1200u, 0);
    }

    uint8_t pkt[128];
    memset(pkt, 0, sizeof(pkt));
    size_t pos = 0;
    pkt[pos++] = 0x8Fu;
    pkt[pos++] = 205u;
    pos += 2;
    wr_be32(pkt + pos, 1u); pos += 4;
    wr_be32(pkt + pos, 2u); pos += 4;
    wr_be16(pkt + pos, seq); pos += 2;
    wr_be16(pkt + pos, 28u); pos += 2;
    pkt[pos++] = 0; pkt[pos++] = 0; pkt[pos++] = 100u; /* ref time */
    pkt[pos++] = 1u;

    /* Two 1-bit status vector chunks: bit15=1, bit14=0, 14 bits alternating 10101010101010 = 0x2AAA */
    wr_be16(pkt + pos, 0xAAAAu); pos += 2;
    wr_be16(pkt + pos, 0xAAAAu); pos += 2;

    /* 14 received packets -> 14 1-byte small deltas */
    for (int i = 0; i < 14; i++) {
        pkt[pos++] = 8u; /* 2 ms */
    }
    while ((pos & 3u) != 0u) pkt[pos++] = 0u;
    wr_be16(pkt + 2, (uint16_t)((pos / 4u) - 1u));

    uint32_t new_bps = 0;
    int rc = tailrtc_bwe_on_twcc_feedback(&bwe, pkt, pos, t + 100000LL, &new_bps);
    CHECK(rc >= 0);
    CHECK(bwe.target_bps < init_bps);
}

static size_t build_twcc_header(uint8_t *buf,
                                uint16_t base_seq,
                                uint16_t count,
                                uint32_t ref_time_64ms,
                                uint8_t fb_cnt)
{
    size_t pos = 0;
    buf[pos++] = 0x8Fu; /* V=2, P=0, FMT=15 */
    buf[pos++] = 205u;  /* PT=RTPFB */
    pos += 2;           /* length filled at end */
    wr_be32(buf + pos, 0x11111111u); pos += 4;
    wr_be32(buf + pos, 0x22222222u); pos += 4;
    wr_be16(buf + pos, base_seq);    pos += 2;
    wr_be16(buf + pos, count);       pos += 2;
    buf[pos++] = (uint8_t)((ref_time_64ms >> 16) & 0xFFu);
    buf[pos++] = (uint8_t)((ref_time_64ms >> 8) & 0xFFu);
    buf[pos++] = (uint8_t)(ref_time_64ms & 0xFFu);
    buf[pos++] = fb_cnt;
    return pos;
}

static size_t finalize_twcc(uint8_t *buf, size_t pos)
{
    while ((pos & 3u) != 0u) {
        buf[pos++] = 0u;
    }
    wr_be16(buf + 2, (uint16_t)((pos / 4u) - 1u));
    return pos;
}

static void test_twcc_2bit_vector_signed_deltas_sym3_and_late_arrival(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);

    /* Send 7 packets */
    int64_t t = 2000000LL;
    for (uint16_t i = 0; i < 7u; i++) {
        tailrtc_bwe_on_packet_sent(&bwe, (uint16_t)(50u + i), t + (int64_t)i * 6000LL, 1200u, 0);
    }

    /* 2-bit status vector chunk (bit15=1, bit14=1): 7 symbols:
     *   pkt 0: sym=1 (small delta: +4 = +1 ms)
     *   pkt 1: sym=2 (2-byte positive delta: +400 = +100 ms)
     *   pkt 2: sym=2 (2-byte negative delta: -40 = -10 ms)
     *   pkt 3: sym=3 (received, no delta)
     *   pkt 4: sym=0 (not received -> will arrive late in feedback #2)
     *   pkt 5: sym=1 (small delta: +8 = +2 ms)
     *   pkt 6: sym=3 (received, no delta)
     */
    uint16_t chunk2 = (uint16_t)(0xC000u |
                                 (1u << 12) |
                                 (2u << 10) |
                                 (2u << 8)  |
                                 (3u << 6)  |
                                 (0u << 4)  |
                                 (1u << 2)  |
                                 (3u << 0));

    uint8_t pkt[128];
    memset(pkt, 0, sizeof(pkt));
    size_t pos = build_twcc_header(pkt, 50u, 7u, 100u, 1u);
    wr_be16(pkt + pos, chunk2); pos += 2;
    pkt[pos++] = 4u;                            /* pkt 0: +1 ms */
    wr_be16(pkt + pos, (uint16_t)400); pos += 2; /* pkt 1: +100 ms */
    wr_be16(pkt + pos, (uint16_t)(int16_t)(-40)); pos += 2; /* pkt 2: -10 ms */
    /* pkt 3: sym=3 (0 bytes) */
    /* pkt 4: sym=0 (0 bytes) */
    pkt[pos++] = 8u;                            /* pkt 5: +2 ms */
    /* pkt 6: sym=3 (0 bytes) */
    pos = finalize_twcc(pkt, pos);

    uint32_t out_bps = 0;
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, pos, t + 100000LL, &out_bps) >= 0);

    /* sym=1,2,3 must all be reported=2 (received); sym=0 must be reported=1 (lost) */
    CHECK(bwe.sent_ring[50u & TAILRTC_BWE_PKT_MASK].reported == 2u);
    CHECK(bwe.sent_ring[51u & TAILRTC_BWE_PKT_MASK].reported == 2u);
    CHECK(bwe.sent_ring[52u & TAILRTC_BWE_PKT_MASK].reported == 2u);
    CHECK(bwe.sent_ring[53u & TAILRTC_BWE_PKT_MASK].reported == 2u);
    CHECK(bwe.sent_ring[54u & TAILRTC_BWE_PKT_MASK].reported == 1u);
    CHECK(bwe.sent_ring[55u & TAILRTC_BWE_PKT_MASK].reported == 2u);
    CHECK(bwe.sent_ring[56u & TAILRTC_BWE_PKT_MASK].reported == 2u);

    /* sym=3 must NOT be counted as lost: 6 received, 1 lost */
    CHECK(bwe.loss_win_recv == 6u);
    CHECK(bwe.loss_win_lost == 1u);
    CHECK(bwe.ack_count == 1u);
    CHECK(bwe.ack_ring[0].bytes == 6u * 1200u);

    /* Feedback #2: late arrival of seq 54 (previously st=0, now st=1) */
    uint8_t pkt2[64];
    memset(pkt2, 0, sizeof(pkt2));
    uint8_t d1[1] = {12u};
    size_t pos2 = build_twcc_rl_small(pkt2, 54u, 1u, 101u, 2u, d1);
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt2, pos2, t + 164000LL, &out_bps) >= 0);

    /* Late arrival must transition reported 1 -> 2, update acked bytes and loss_win_recv */
    CHECK(bwe.sent_ring[54u & TAILRTC_BWE_PKT_MASK].reported == 2u);
    CHECK(bwe.loss_win_recv == 7u);
    CHECK(bwe.ack_count == 2u);
    CHECK(bwe.ack_ring[1].bytes == 1200u);
}

static void test_twcc_wraparound_and_atomic_rejection(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);

    /* 16-bit base_seq wraparound: 0xFFF8 -> 0x0007 (16 packets) + 24-bit ref_time 0xFFFFFE -> 0x000002 */
    int64_t t = 3000000LL;
    uint8_t deltas[16];
    for (uint16_t i = 0; i < 16u; i++) {
        uint16_t seq = (uint16_t)(0xFFF8u + i);
        tailrtc_bwe_on_packet_sent(&bwe, seq, t + (int64_t)i * 2000LL, 1000u, 0);
        deltas[i] = 8u; /* 2 ms */
    }

    uint8_t pkt1[128];
    memset(pkt1, 0, sizeof(pkt1));
    size_t len1 = build_twcc_rl_small(pkt1, 0xFFF8u, 8u, 0xFFFFFEu, 1u, deltas);
    uint32_t out_bps = 0;
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt1, len1, t + 50000LL, &out_bps) >= 0);
    CHECK(bwe.has_ref_time == 1);
    CHECK(bwe.last_ref_time_24 == 0xFFFFFE);
    CHECK(bwe.ref_time_base_us == 0);

    uint8_t pkt2[128];
    memset(pkt2, 0, sizeof(pkt2));
    size_t len2 = build_twcc_rl_small(pkt2, 0x0000u, 8u, 0x000002u, 2u, deltas + 8);
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt2, len2, t + 306000LL, &out_bps) >= 0);
    CHECK(bwe.last_ref_time_24 == 0x000002);
    /* (0x000002 - 0xFFFFFE) & 0xFFFFFF = +4 units * 64000 us = +256000 us */
    CHECK(bwe.ref_time_base_us == 256000LL);

    for (uint16_t i = 0; i < 16u; i++) {
        uint16_t seq = (uint16_t)(0xFFF8u + i);
        CHECK(bwe.sent_ring[seq & TAILRTC_BWE_PKT_MASK].reported == 2u);
    }

    /* Snapshot entire BWE state and verify ZERO mutation on malformed/truncated packets */
    tailrtc_bwe_t snapshot = bwe;

    /* Case A: RL chunk with run == 0 and a different ref_time (0x123456) */
    uint8_t bad_rl[24];
    memset(bad_rl, 0, sizeof(bad_rl));
    size_t pos = build_twcc_header(bad_rl, 0x0008u, 4u, 0x123456u, 3u);
    wr_be16(bad_rl + pos, (uint16_t)(1u << 13)); /* sym=1, run=0 */
    pos += 2;
    pos = finalize_twcc(bad_rl, pos);
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, bad_rl, pos, t + 400000LL, &out_bps) < 0);
    CHECK(memcmp(&bwe, &snapshot, sizeof(bwe)) == 0);

    /* Case B: Truncated 2-byte delta (2-bit vector has sym=2 needing 2 bytes, only 1 byte left) */
    uint8_t trunc_2b[23];
    memset(trunc_2b, 0, sizeof(trunc_2b));
    pos = build_twcc_header(trunc_2b, 0x0008u, 1u, 0x222222u, 4u);
    wr_be16(trunc_2b + pos, (uint16_t)(0xC000u | (2u << 12)));
    pos += 2;
    trunc_2b[pos++] = 0x00u; /* only 1 byte of 2-byte delta */
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, trunc_2b, pos, t + 450000LL, &out_bps) < 0);
    CHECK(memcmp(&bwe, &snapshot, sizeof(bwe)) == 0);

    /* Case C: Truncated 1-byte deltas with valid first few packets in sent_ring */
    tailrtc_bwe_on_packet_sent(&bwe, 0x0010u, t + 500000LL, 1200u, 0);
    tailrtc_bwe_on_packet_sent(&bwe, 0x0011u, t + 502000LL, 1200u, 0);
    snapshot = bwe;
    uint8_t trunc_1b[24];
    memset(trunc_1b, 0, sizeof(trunc_1b));
    pos = build_twcc_header(trunc_1b, 0x0010u, 10u, 0x333333u, 5u);
    wr_be16(trunc_1b + pos, (uint16_t)((1u << 13) | 10u)); /* 10 small deltas needed */
    pos += 2;
    trunc_1b[pos++] = 4u;
    trunc_1b[pos++] = 4u; /* only 2 bytes present */
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, trunc_1b, pos, t + 520000LL, &out_bps) < 0);
    CHECK(memcmp(&bwe, &snapshot, sizeof(bwe)) == 0);
}

static void test_acked_bitrate_250ms_intervals(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);

    /* Steady 2.0 Mbps traffic: 50 packets x 1250 B = 62,500 B per 250 ms feedback interval.
     * Each feedback arrives every 250 ms -> must measure ~2.0 Mbps (within +/-15%), NOT 4.0 Mbps. */
    uint16_t seq = 1u;
    int64_t send_us = 1000000LL;
    int64_t recv_us = 1010000LL;
    uint8_t fb_cnt = 0;

    for (int round = 0; round < 8; round++) {
        uint8_t deltas[50];
        uint16_t base = seq;
        uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
        int64_t ref_us = (int64_t)ref_64ms * 64000LL;
        int64_t prev_r = ref_us;

        for (int i = 0; i < 50; i++) {
            tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1250u, 0);
            int64_t d = (recv_us - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[i] = (uint8_t)d;
            prev_r += d * 250LL;
            send_us += 5000LL; /* 50 * 5 ms = 250 ms per report */
            recv_us += 5000LL;
        }

        uint8_t pkt[256];
        size_t plen = build_twcc_rl_small(pkt, base, 50u, ref_64ms, fb_cnt++, deltas);
        uint32_t out_bps = 0;
        CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &out_bps) >= 0);
    }

    CHECK(bwe.acked_bps >= 1700000.0 && bwe.acked_bps <= 2300000.0);
}

static void test_idle_alr_jitter_and_had_overuse_decay(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 20000000u);

    uint16_t seq = 1u;
    int64_t send_us = 1000000LL;
    int64_t recv_us = 1020000LL;
    uint8_t fb_cnt = 0;

    /* Phase 1: Clean active ~12 Mbps delivery -> ramp BWE up above 10 Mbps */
    for (int round = 0; round < 60; round++) {
        uint8_t deltas[12];
        uint16_t base = seq;
        uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
        int64_t ref_us = (int64_t)ref_64ms * 64000LL;
        int64_t prev_r = ref_us;
        for (int i = 0; i < 12; i++) {
            tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1200u, 0);
            int64_t d = (recv_us - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[i] = (uint8_t)d;
            prev_r += d * 250LL;
            send_us += 800LL;
            recv_us += 800LL;
        }
        send_us += 40000LL;
        recv_us += 40000LL;
        uint8_t pkt[256];
        size_t plen = build_twcc_rl_small(pkt, base, 12u, ref_64ms, fb_cnt++, deltas);
        uint32_t out_bps = 0;
        CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &out_bps) >= 0);
    }
    uint32_t peak_bps = bwe.target_bps;
    CHECK(peak_bps >= 10000000u);

    /* Phase 2: Static keepalive (~100 kbps) with occluded-Space scheduling delay ramp (+20 ms/burst).
     * Must NOT collapse target_bps to 300 kbps and must NOT latch had_overuse. */
    for (int round = 0; round < 25; round++) {
        uint8_t deltas[1];
        uint16_t base = seq;
        uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
        int64_t ref_us = (int64_t)ref_64ms * 64000LL;
        tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1200u, 0);
        int64_t d = (recv_us - ref_us) / 250LL;
        if (d < 0) d = 0;
        if (d > 255) d = 255;
        deltas[0] = (uint8_t)d;

        send_us += 100000LL; /* ~96 kbps */
        recv_us += 120000LL; /* +20 ms scheduling jitter per burst */

        uint8_t pkt[64];
        size_t plen = build_twcc_rl_small(pkt, base, 1u, ref_64ms, fb_cnt++, deltas);
        uint32_t out_bps = 0;
        CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &out_bps) >= 0);
    }
    CHECK(bwe.acked_bps < 500000.0);
    CHECK(bwe.target_bps >= peak_bps);
    CHECK(bwe.had_overuse == 0);

    /* Phase 3: Simulate a real overuse event, then 9 seconds of clean operation ->
     * had_overuse must decay back to 0. */
    bwe.had_overuse = 1;
    bwe.last_decrease_us = send_us;
    bwe.last_loss_rate = 0.0;
    send_us += 9000000LL;
    recv_us += 9000000LL;
    {
        uint8_t deltas[1];
        uint16_t base = seq;
        uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
        int64_t ref_us = (int64_t)ref_64ms * 64000LL;
        tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1200u, 0);
        int64_t d = (recv_us - ref_us) / 250LL;
        if (d < 0) d = 0;
        if (d > 255) d = 255;
        deltas[0] = (uint8_t)d;
        uint8_t pkt[64];
        size_t plen = build_twcc_rl_small(pkt, base, 1u, ref_64ms, fb_cnt++, deltas);
        uint32_t out_bps = 0;
        CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &out_bps) >= 0);
    }
    CHECK(bwe.had_overuse == 0);
}

static void test_severe_congestion_high_send_low_ack(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 20000000u);
    CHECK(bwe.target_bps == 4000000u);

    /* Severe congestion with deep queue and 0% loss:
     * - Sender pushes 4.8 Mbps (1200 B every 2 ms -> 32 pkts per 64 ms round).
     * - Bottleneck delivers only 300 kbps (1200 B every 32 ms -> 2 pkts per 64 ms round).
     * - acked_bps is ~300 kbps (< 500 kbps), but sent_bps is ~4.8 Mbps.
     * The idle/ALR guard MUST check sent_bps (not acked_bps) so BWE drops aggressively
     * to ~300 kbps instead of staying stuck at 4 Mbps. */
    uint16_t send_seq = 1u;
    uint16_t ack_seq = 1u;
    int64_t send_us = 1000000LL;
    int64_t recv_us = 1020000LL;
    uint8_t fb_cnt = 0;

    for (int round = 0; round < 18; round++) {
        /* 32 packets sent over 64 ms -> 4.8 Mbps send rate */
        for (int s = 0; s < 32; s++) {
            tailrtc_bwe_on_packet_sent(&bwe, send_seq++, send_us, 1200u, 0);
            send_us += 2000LL;
        }

        /* 2 packets delivered over 64 ms (32 ms apart) -> 300 kbps acked rate, 0% loss */
        uint16_t base = ack_seq;
        uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
        int64_t ref_us = (int64_t)ref_64ms * 64000LL;
        int64_t prev_r = ref_us;
        uint8_t deltas[2];
        for (int a = 0; a < 2; a++) {
            int64_t d = (recv_us - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[a] = (uint8_t)d;
            prev_r += d * 250LL;
            recv_us += 32000LL;
            ack_seq++;
        }

        uint8_t pkt[64];
        size_t plen = build_twcc_rl_small(pkt, base, 2u, ref_64ms, fb_cnt++, deltas);
        uint32_t out_bps = 0;
        CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &out_bps) >= 0);
    }

    CHECK(bwe.sent_bps >= 4000000.0);
    CHECK(bwe.acked_bps > 0.0 && bwe.acked_bps <= 400000.0);
    CHECK(bwe.target_bps <= 500000u);
    CHECK(bwe.had_overuse == 1);
}

static void test_reordered_twcc_after_ring_wraparound(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);
    uint32_t start_bps = bwe.target_bps;

    /* Send seqs 0..4999 so seqs 0..903 are overwritten in the 4096-slot sent_ring */
    int64_t t = 1000000LL;
    for (uint16_t seq = 0u; seq < 5000u; seq++) {
        tailrtc_bwe_on_packet_sent(&bwe, seq, t, 1200u, 0);
        t += 1000LL;
    }

    /* Report 100..199 received first (out-of-order ahead of 0..99) */
    uint8_t deltas[100];
    memset(deltas, 4u, sizeof(deltas)); /* 1 ms per packet */
    uint8_t fb_recv[256];
    memset(fb_recv, 0, sizeof(fb_recv));
    size_t recv_len = build_twcc_rl_small(fb_recv, 100u, 100u, 100u, 1u, deltas);
    uint32_t out_bps = 0;
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, fb_recv, recv_len, t + 20000LL, &out_bps) >= 0);

    /* Now report 0..99 lost (run-length chunk: sym=0, run=100) */
    uint8_t fb_lost[64];
    memset(fb_lost, 0, sizeof(fb_lost));
    size_t pos = build_twcc_header(fb_lost, 0u, 100u, 101u, 2u);
    wr_be16(fb_lost + pos, 100u); /* bit15=0 (RL), sym=0 (not received), run=100 */
    pos += 2;
    size_t lost_len = finalize_twcc(fb_lost, pos);

    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, fb_lost, lost_len, t + 40000LL, &out_bps) >= 0);
    CHECK(bwe.last_loss_rate > 0.4);
    CHECK(bwe.target_bps < start_bps);
    uint32_t backed_off_bps = bwe.target_bps;

    /* Replay 0..99 lost after loss-decrease cooldown -> must NOT double-count */
    CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, fb_lost, lost_len, t + 600000LL, &out_bps) >= 0);
    CHECK(bwe.loss_win_lost == 0u);
    CHECK(bwe.target_bps == backed_off_bps);
}

static void test_owd_slow_queue_ramp_vs_route_shift(void)
{
    /* Part A: Slow queue growing +2 ms every 50 ms for 5 s (200 ms total growth)
     * must NOT trigger false route-shift resets. */
    {
        tailrtc_bwe_t bwe;
        tailrtc_bwe_init(&bwe, 300000u, 20000000u);
        uint16_t seq = 1u;
        int64_t send_us = 1000000LL;
        int64_t recv_us = 1020000LL;
        uint8_t fb_cnt = 0;

        for (int round = 0; round <= 100; round++) {
            uint8_t deltas[1];
            uint16_t base = seq;
            uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
            int64_t ref_us = (int64_t)ref_64ms * 64000LL;
            tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1200u, 0);
            int64_t d = (recv_us - ref_us) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[0] = (uint8_t)d;

            uint8_t pkt[64];
            size_t plen = build_twcc_rl_small(pkt, base, 1u, ref_64ms, fb_cnt++, deltas);
            uint32_t out_bps = 0;
            CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &out_bps) >= 0);

            send_us += 50000LL;
            recv_us += 52000LL; /* +2 ms queue growth per 50 ms feedback */
        }
        CHECK(bwe.qdelay_ms >= 180.0);
    }

    /* Part B: Permanent +80 ms route shift held flat (+/-1 ms) for 800 ms
     * must reset OWD baseline cleanly. */
    {
        tailrtc_bwe_t bwe;
        tailrtc_bwe_init(&bwe, 300000u, 20000000u);
        uint16_t seq = 1u;
        int64_t send_us = 1000000LL;
        int64_t base_owd_us = 20000LL;
        uint8_t fb_cnt = 0;

        /* Initial baseline sample */
        for (int round = 0; round < 19; round++) {
            int64_t owd_us = base_owd_us;
            if (round >= 1) {
                /* +80 ms shift with +/-1 ms jitter */
                owd_us = base_owd_us + 80000LL + ((round & 1) ? 1000LL : -1000LL);
            }
            int64_t recv_us = send_us + owd_us;
            uint8_t deltas[1];
            uint16_t base = seq;
            uint32_t ref_64ms = (uint32_t)(recv_us / 64000LL);
            int64_t ref_us = (int64_t)ref_64ms * 64000LL;
            tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us, 1200u, 0);
            int64_t d = (recv_us - ref_us) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[0] = (uint8_t)d;

            uint8_t pkt[64];
            size_t plen = build_twcc_rl_small(pkt, base, 1u, ref_64ms, fb_cnt++, deltas);
            uint32_t out_bps = 0;
            CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &out_bps) >= 0);

            send_us += 50000LL;
        }
        CHECK(bwe.qdelay_ms <= 5.0);
    }
}

static void ramp_bwe_to_25mbps(tailrtc_bwe_t *bwe, uint16_t *seq, int64_t *send_us,
                               int64_t base_owd_us, uint8_t *fb_cnt)
{
    /* Clean active ~20 Mbps delivery -> ramp target_bps to 25 Mbps */
    for (int round = 0; round < 260; round++) {
        uint8_t deltas[40];
        uint16_t base = *seq;
        int64_t first_recv_us = *send_us + base_owd_us;
        uint32_t ref_64ms = (uint32_t)(first_recv_us / 64000LL);
        int64_t prev_r = (int64_t)ref_64ms * 64000LL;

        for (int i = 0; i < 40; i++) {
            int64_t pkt_send_us = *send_us + (int64_t)i * 500LL;
            int64_t pkt_recv_us = pkt_send_us + base_owd_us;
            tailrtc_bwe_on_packet_sent(bwe, (*seq)++, pkt_send_us, 1250u, 0);
            int64_t d = (pkt_recv_us - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[i] = (uint8_t)d;
            prev_r += d * 250LL;
        }
        *send_us += 20000LL; /* 40 * 1250 B / 20 ms = 20 Mbps */

        uint8_t pkt[256];
        size_t plen = build_twcc_rl_small(pkt, base, 40u, ref_64ms, (*fb_cnt)++, deltas);
        uint32_t out_bps = 0;
        CHECK(tailrtc_bwe_on_twcc_feedback(bwe, pkt, plen, *send_us, &out_bps) >= 0);
    }
    CHECK(bwe->target_bps == 25000000u);
}

static void test_semi_idle_occluded_space_app_nap(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);

    uint16_t seq = 1u;
    int64_t send_us = 1000000LL;
    int64_t base_owd_us = 15000LL;
    uint8_t fb_cnt = 0;

    ramp_bwe_to_25mbps(&bwe, &seq, &send_us, base_owd_us, &fb_cnt);

    /* Phase 2: Semi-idle 4K (~1.2 Mbps, 0% loss) with periodic 200-350 ms
     * occluded-Space App Nap receive coalescing spikes. target_bps must stay
     * >= 15 Mbps (never crash to 300 kbps-1 Mbps). */
    const int spike_rounds[] = {20, 60, 100, 140, 180, 220};
    const int spike_ms[]     = {200, 280, 350, 250, 320, 350};
    const int num_spikes = (int)(sizeof(spike_rounds) / sizeof(spike_rounds[0]));
    double max_seen_qdelay_ms = 0.0;
    uint32_t min_seen_target_bps = bwe.target_bps;

    for (int round = 0; round < 250; round++) {
        int nap_ms = 0;
        for (int s = 0; s < num_spikes; s++) {
            if (round == spike_rounds[s]) {
                nap_ms = spike_ms[s];
                break;
            }
        }

        if (nap_ms > 0) {
            /* App Nap delays Chrome's receive/TWCC thread by nap_ms while the
             * sender keeps emitting 1.2 Mbps (6 x 1250 B every 50 ms). On wake,
             * the buffered earliest burst is stamped +nap_ms late (qdelay_ms
             * spikes to 200-350 ms), followed immediately by the caught-up
             * bursts draining back to baseline OWD. */
            int nap_slots = nap_ms / 50;
            uint16_t slot_base[8];
            int64_t nap_start_us = send_us;
            for (int slot = 0; slot < nap_slots; slot++) {
                slot_base[slot] = seq;
                for (int i = 0; i < 6; i++) {
                    tailrtc_bwe_on_packet_sent(&bwe, seq++, send_us + (int64_t)i * 1000LL, 1250u, 0);
                }
                send_us += 50000LL;
            }
            /* Deliver each buffered slot on wake-up (all stamped near wake time) */
            int64_t wake_recv_us = nap_start_us + (int64_t)nap_ms * 1000LL + base_owd_us;
            for (int slot = 0; slot < nap_slots; slot++) {
                int64_t slot_recv_us = wake_recv_us + (int64_t)slot * 2000LL;
                uint32_t ref_64ms = (uint32_t)(slot_recv_us / 64000LL);
                int64_t prev_r = (int64_t)ref_64ms * 64000LL;
                uint8_t deltas[6];
                for (int i = 0; i < 6; i++) {
                    int64_t pkt_recv_us = slot_recv_us + (int64_t)i * 250LL;
                    int64_t d = (pkt_recv_us - prev_r) / 250LL;
                    if (d < 0) d = 0;
                    if (d > 255) d = 255;
                    deltas[i] = (uint8_t)d;
                    prev_r += d * 250LL;
                }
                uint8_t pkt[128];
                size_t plen = build_twcc_rl_small(pkt, slot_base[slot], 6u, ref_64ms, fb_cnt++, deltas);
                uint32_t out_bps = 0;
                CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us + (int64_t)slot * 2000LL, &out_bps) >= 0);
                if (bwe.qdelay_ms > max_seen_qdelay_ms) max_seen_qdelay_ms = bwe.qdelay_ms;
                if (bwe.target_bps < min_seen_target_bps) min_seen_target_bps = bwe.target_bps;
            }
            round += nap_slots - 1;
            continue;
        }

        /* Normal 50 ms semi-idle round: 6 x 1250 B = 7500 B -> 1.2 Mbps */
        uint8_t deltas[6];
        uint16_t base = seq;
        int64_t first_recv_us = send_us + base_owd_us;
        uint32_t ref_64ms = (uint32_t)(first_recv_us / 64000LL);
        int64_t prev_r = (int64_t)ref_64ms * 64000LL;
        for (int i = 0; i < 6; i++) {
            int64_t pkt_send_us = send_us + (int64_t)i * 1000LL;
            int64_t pkt_recv_us = pkt_send_us + base_owd_us;
            tailrtc_bwe_on_packet_sent(&bwe, seq++, pkt_send_us, 1250u, 0);
            int64_t d = (pkt_recv_us - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[i] = (uint8_t)d;
            prev_r += d * 250LL;
        }
        send_us += 50000LL;

        uint8_t pkt[128];
        size_t plen = build_twcc_rl_small(pkt, base, 6u, ref_64ms, fb_cnt++, deltas);
        uint32_t out_bps = 0;
        CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, send_us, &out_bps) >= 0);
        if (bwe.qdelay_ms > max_seen_qdelay_ms) max_seen_qdelay_ms = bwe.qdelay_ms;
        if (bwe.target_bps < min_seen_target_bps) min_seen_target_bps = bwe.target_bps;
    }

    CHECK(bwe.sent_bps >= 800000.0 && bwe.sent_bps <= 1800000.0);
    CHECK(max_seen_qdelay_ms >= 200.0);
    CHECK(min_seen_target_bps >= 15000000u);
    CHECK(bwe.target_bps >= 15000000u);
}

static void test_semi_idle_slow_204_to_200_bottleneck(void)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);

    uint16_t seq = 1u;
    int64_t send_us = 1000000LL;
    int64_t base_owd_us = 15000LL;
    uint8_t fb_cnt = 0;

    ramp_bwe_to_25mbps(&bwe, &seq, &send_us, base_owd_us, &fb_cnt);

    /* Phase 2: Send 2.04 Mbps (1020 B every 4000 us) over a 2.00 Mbps FIFO
     * bottleneck (4080 us serialization per packet, 0% loss, +20 ms/s queue
     * ramp) for 15 s. Sustained qdelay > 145 ms for >= 1 s must override
     * semi-idle suppression and back off cleanly instead of staying at 25 Mbps. */
    int64_t link_free_us = send_us;
    for (int round = 0; round < 375; round++) {
        uint8_t deltas[10];
        uint16_t base = seq;
        int64_t recv_us[10];

        for (int i = 0; i < 10; i++) {
            int64_t pkt_send_us = send_us + (int64_t)i * 4000LL;
            tailrtc_bwe_on_packet_sent(&bwe, seq++, pkt_send_us, 1020u, 0);
            int64_t tx_start = (pkt_send_us > link_free_us) ? pkt_send_us : link_free_us;
            int64_t tx_end = tx_start + 4080LL;
            link_free_us = tx_end;
            recv_us[i] = tx_end + base_owd_us;
        }
        send_us += 40000LL;

        uint32_t ref_64ms = (uint32_t)(recv_us[0] / 64000LL);
        int64_t prev_r = (int64_t)ref_64ms * 64000LL;
        for (int i = 0; i < 10; i++) {
            int64_t d = (recv_us[i] - prev_r) / 250LL;
            if (d < 0) d = 0;
            if (d > 255) d = 255;
            deltas[i] = (uint8_t)d;
            prev_r += d * 250LL;
        }

        uint8_t pkt[128];
        size_t plen = build_twcc_rl_small(pkt, base, 10u, ref_64ms, fb_cnt++, deltas);
        uint32_t out_bps = 0;
        CHECK(tailrtc_bwe_on_twcc_feedback(&bwe, pkt, plen, recv_us[9], &out_bps) >= 0);
    }

    CHECK(bwe.had_overuse == 1);
    CHECK(bwe.target_bps <= 4000000u);
}

static void test_initial_rtt_bwe_start(void)
{
    tailrtc_bwe_t bwe;
    uint32_t bps = 0;

    /* WAN / DERP (>= 20 ms) or unmeasured (0 ms): stay at 4 Mbps */
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);
    CHECK(tailrtc_bwe_on_initial_rtt(&bwe, 0.0, &bps) == 0);
    CHECK(tailrtc_bwe_on_initial_rtt(&bwe, 20.0, &bps) == 0);
    CHECK(tailrtc_bwe_on_initial_rtt(&bwe, 45.0, &bps) == 0);
    CHECK(bwe.target_bps == 4000000u);

    /* Home Wi-Fi (15 <= rtt < 20 ms): jump immediately to 10 Mbps */
    CHECK(tailrtc_bwe_on_initial_rtt(&bwe, 15.0, &bps) == 1);
    CHECK(bps == 10000000u);
    CHECK(bwe.target_bps == 10000000u);

    /* LAN (< 15 ms): jump immediately to 12 Mbps, idempotent on second call */
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);
    CHECK(tailrtc_bwe_on_initial_rtt(&bwe, 2.5, &bps) == 1);
    CHECK(bps == 12000000u);
    CHECK(bwe.target_bps == 12000000u);
    CHECK(tailrtc_bwe_on_initial_rtt(&bwe, 1.0, &bps) == 0);

    /* Respects max_bps cap below 12 Mbps */
    tailrtc_bwe_init(&bwe, 300000u, 8000000u);
    CHECK(tailrtc_bwe_on_initial_rtt(&bwe, 1.2, &bps) == 1);
    CHECK(bps == 8000000u);

    /* Ignored once TWCC feedback has started */
    tailrtc_bwe_init(&bwe, 300000u, 25000000u);
    bwe.num_deltas = 1;
    CHECK(tailrtc_bwe_on_initial_rtt(&bwe, 1.0, &bps) == 0);
    CHECK(bwe.target_bps == 4000000u);
}

typedef struct {
    uint32_t phase1_end_target_bps;
    uint32_t phase2_peak_target_bps;
    uint32_t phase2_end_target_bps;
    double phase2_peak_q_ms;
    uint32_t phase2_sent_pkts;
    uint32_t phase2_lost_pkts;
} wan_sim_res_t;

static void run_two_phase_link_sim(double rtt_ms,
                                   double cap_bps,
                                   double queue_max_ms,
                                   uint32_t max_bps,
                                   double phase1_sec,
                                   double phase1_demand_bps,
                                   double phase2_sec,
                                   double phase2_demand_bps,
                                   wan_sim_res_t *out)
{
    tailrtc_bwe_t bwe;
    tailrtc_bwe_init(&bwe, 300000u, max_bps);
    uint32_t init_bps = 0;
    tailrtc_bwe_on_initial_rtt(&bwe, rtt_ms, &init_bps);
    tailrtc_bwe_on_rtt(&bwe, rtt_ms, 1000000LL);

    const int64_t frame_us = 16667LL;
    const int64_t one_way_us = (int64_t)(rtt_ms * 500.0);
    const double qmax_us = queue_max_ms * 1000.0;
    const int p1_frames = (int)(phase1_sec * 60.0);
    const int total_frames = p1_frames + (int)(phase2_sec * 60.0);

    typedef struct { uint16_t seq; int64_t recv_us; uint8_t valid; } rx_slot_t;
    typedef struct { int64_t deliver_us; size_t len; uint8_t buf[2048]; } fb_item_t;
    static rx_slot_t rx_ring[4096];
    static fb_item_t fb_q[64];
    memset(rx_ring, 0, sizeof(rx_ring));
    memset(fb_q, 0, sizeof(fb_q));

    int fb_head = 0, fb_tail = 0;
    int64_t now_us = 1000000LL;
    int64_t queue_drain_us = now_us;
    int64_t last_fb_us = now_us;
    uint16_t next_seq = 1u;
    uint16_t next_fb_seq = 1u;
    uint16_t highest_rx_seq = 0u;
    int has_rx = 0;
    uint8_t fb_cnt = 0u;
    double byte_credit = 0.0;

    memset(out, 0, sizeof(*out));

    for (int f = 0; f < total_frames; f++) {
        now_us += frame_us;

        /* Deliver ready TWCC feedback packets */
        while (fb_head != fb_tail && fb_q[fb_head].deliver_us <= now_us) {
            uint32_t new_bps = 0;
            CHECK(tailrtc_bwe_on_twcc_feedback(&bwe,
                                               fb_q[fb_head].buf,
                                               fb_q[fb_head].len,
                                               fb_q[fb_head].deliver_us,
                                               &new_bps) >= 0);
            fb_head = (fb_head + 1) & 63;
        }

        int in_p2 = (f >= p1_frames);
        double demand = in_p2 ? phase2_demand_bps : phase1_demand_bps;
        double send_bps = (demand < (double)bwe.target_bps) ? demand : (double)bwe.target_bps;
        byte_credit += send_bps * ((double)frame_us / 1e6) / 8.0;
        uint32_t frame_bytes = (uint32_t)byte_credit;
        byte_credit -= (double)frame_bytes;

        uint32_t npkts = (frame_bytes + 1199u) / 1200u;
        for (uint32_t k = 0; k < npkts; k++) {
            uint16_t sz = (frame_bytes > 1200u) ? 1200u : (uint16_t)frame_bytes;
            frame_bytes -= sz;
            int64_t send_us = now_us + (npkts > 1u ? (int64_t)k * 4000LL / (int64_t)npkts : 0LL);
            uint16_t seq = next_seq++;
            tailrtc_bwe_on_packet_sent(&bwe, seq, send_us, sz, 0);
            if (in_p2) out->phase2_sent_pkts++;

            if (queue_drain_us < send_us) queue_drain_us = send_us;
            int64_t q_wait_us = queue_drain_us - send_us;
            int64_t ser_us = (int64_t)(((double)sz * 8.0 * 1e6) / cap_bps);
            if (ser_us < 1LL) ser_us = 1LL;
            if ((double)(q_wait_us + ser_us) > qmax_us) {
                rx_ring[seq & 4095u].valid = 0;
                if (in_p2) out->phase2_lost_pkts++;
                continue;
            }
            queue_drain_us += ser_us;
            double q_ms = (double)(queue_drain_us - send_us) / 1000.0;
            if (in_p2 && q_ms > out->phase2_peak_q_ms) out->phase2_peak_q_ms = q_ms;

            int64_t recv_us = queue_drain_us + one_way_us;
            rx_ring[seq & 4095u].seq = seq;
            rx_ring[seq & 4095u].recv_us = recv_us;
            rx_ring[seq & 4095u].valid = 1;
            if (!has_rx || (int16_t)(seq - highest_rx_seq) > 0) {
                has_rx = 1;
                highest_rx_seq = seq;
            }
        }

        if (f == p1_frames - 1) {
            out->phase1_end_target_bps = bwe.target_bps;
        }
        if (in_p2 && bwe.target_bps > out->phase2_peak_target_bps) {
            out->phase2_peak_target_bps = bwe.target_bps;
        }

        /* Emit TWCC feedback every 50 ms for packets arrived by now_us */
        if (has_rx && (now_us - last_fb_us) >= 50000LL) {
            uint16_t end_seq = next_fb_seq;
            uint16_t count = 0u;
            uint16_t span = (uint16_t)(highest_rx_seq - next_fb_seq + 1u);
            if (span > 256u) span = 256u;
            int64_t first_recv_us = 0;
            int found_any = 0;
            for (uint16_t i = 0; i < span; i++) {
                uint16_t s = (uint16_t)(next_fb_seq + i);
                rx_slot_t *sl = &rx_ring[s & 4095u];
                if (sl->valid && sl->seq == s && sl->recv_us <= now_us) {
                    if (!found_any) {
                        first_recv_us = sl->recv_us;
                        found_any = 1;
                    }
                    count = (uint16_t)(i + 1u);
                    end_seq = (uint16_t)(s + 1u);
                }
            }
            if (found_any && count > 0u) {
                int next_tail = (fb_tail + 1) & 63;
                if (next_tail != fb_head) {
                    uint8_t *buf = fb_q[fb_tail].buf;
                    size_t pos = 0;
                    uint32_t ref_64ms = (uint32_t)(first_recv_us / 64000LL);
                    buf[pos++] = 0x8Fu;
                    buf[pos++] = 205u;
                    pos += 2;
                    wr_be32(buf + pos, 0x11111111u); pos += 4;
                    wr_be32(buf + pos, 0x22222222u); pos += 4;
                    wr_be16(buf + pos, next_fb_seq); pos += 2;
                    wr_be16(buf + pos, count);       pos += 2;
                    buf[pos++] = (uint8_t)((ref_64ms >> 16) & 0xFFu);
                    buf[pos++] = (uint8_t)((ref_64ms >> 8) & 0xFFu);
                    buf[pos++] = (uint8_t)(ref_64ms & 0xFFu);
                    buf[pos++] = fb_cnt++;

                    uint8_t syms[256];
                    int16_t deltas[256];
                    int64_t prev_r = (int64_t)ref_64ms * 64000LL;
                    for (uint16_t i = 0; i < count; i++) {
                        uint16_t s = (uint16_t)(next_fb_seq + i);
                        rx_slot_t *sl = &rx_ring[s & 4095u];
                        if (!sl->valid || sl->seq != s || sl->recv_us > now_us) {
                            syms[i] = 0u;
                            deltas[i] = 0;
                        } else {
                            int64_t d = (sl->recv_us - prev_r) / 250LL;
                            if (d >= 0 && d <= 255) {
                                syms[i] = 1u;
                                deltas[i] = (int16_t)d;
                                prev_r += d * 250LL;
                            } else {
                                if (d < -32768) d = -32768;
                                if (d > 32767) d = 32767;
                                syms[i] = 2u;
                                deltas[i] = (int16_t)d;
                                prev_r += d * 250LL;
                            }
                        }
                    }
                    for (uint16_t i = 0; i < count; i += 7u) {
                        uint16_t chunk = 0xC000u;
                        for (uint16_t j = 0; j < 7u && (i + j) < count; j++) {
                            chunk |= (uint16_t)((syms[i + j] & 3u) << (12u - 2u * j));
                        }
                        wr_be16(buf + pos, chunk); pos += 2;
                    }
                    for (uint16_t i = 0; i < count; i++) {
                        if (syms[i] == 1u) {
                            buf[pos++] = (uint8_t)deltas[i];
                        } else if (syms[i] == 2u) {
                            wr_be16(buf + pos, (uint16_t)deltas[i]); pos += 2;
                        }
                    }
                    while ((pos & 3u) != 0u) buf[pos++] = 0u;
                    wr_be16(buf + 2, (uint16_t)((pos / 4u) - 1u));
                    fb_q[fb_tail].len = pos;
                    fb_q[fb_tail].deliver_us = now_us + one_way_us;
                    fb_tail = next_tail;
                }
                next_fb_seq = end_seq;
                last_fb_us = now_us;
            }
        }
    }

    out->phase2_end_target_bps = bwe.target_bps;
}

static void test_wan_app_limited_burst_and_lan_ramp(void)
{
    tailrtc_bwe_t rtt_bwe;
    tailrtc_bwe_init(&rtt_bwe, 300000u, 60000000u);
    tailrtc_bwe_on_rtt(&rtt_bwe, 0.0, 1000000LL);
    tailrtc_bwe_on_rtt(&rtt_bwe, -5.0, 1000000LL);
    tailrtc_bwe_on_rtt(&rtt_bwe, (double)NAN, 1000000LL);
    CHECK(rtt_bwe.rtt_ms == 0.0 && rtt_bwe.min_rtt_ms == 0.0);
    tailrtc_bwe_on_rtt(&rtt_bwe, 5.0, 1000000LL);
    CHECK(rtt_bwe.rtt_ms == 5.0 && rtt_bwe.min_rtt_ms == 5.0);
    tailrtc_bwe_on_rtt(&rtt_bwe, 210.0, 3000000LL);
    CHECK(rtt_bwe.rtt_ms == 210.0 && rtt_bwe.min_rtt_ms == 5.0);
    tailrtc_bwe_on_rtt(&rtt_bwe, 120.0, 6000000LL);
    CHECK(rtt_bwe.min_rtt_ms == 5.0);
    tailrtc_bwe_on_rtt(&rtt_bwe, 120.0, 11000000LL);
    CHECK(rtt_bwe.rtt_ms == 120.0 && rtt_bwe.min_rtt_ms == 120.0);
    tailrtc_bwe_on_rtt(&rtt_bwe, 6.0, 12000000LL);
    CHECK(rtt_bwe.rtt_ms == 6.0 && rtt_bwe.min_rtt_ms == 6.0);

    /* LAN (5 ms) -> DERP/WAN (120 ms) path transition ages out stale LAN min_rtt
     * and enforces WAN app_cap before a sudden burst. */
    {
        tailrtc_bwe_t tr;
        tailrtc_bwe_init(&tr, 300000u, 60000000u);
        uint32_t init_bps = 0;
        tailrtc_bwe_on_initial_rtt(&tr, 5.0, &init_bps);
        CHECK(tr.min_rtt_ms == 5.0);
        int64_t t_us = 1000000LL;
        uint16_t seq = 1;
        for (int sec = 0; sec < 14; sec++) {
            tailrtc_bwe_on_rtt(&tr, 120.0, t_us);
            for (int f = 0; f < 20; f++) {
                int64_t send_us = t_us + (int64_t)f * 50000LL;
                uint16_t s0 = seq;
                uint8_t deltas[8];
                for (int p = 0; p < 8; p++) {
                    tailrtc_bwe_on_packet_sent(&tr, seq++, send_us + p * 400LL, 1200u, 0);
                    deltas[p] = (p == 0) ? 0u : 2u; /* ~500 us spacing */
                }
                uint8_t fb[128];
                uint32_t ref_64ms = (uint32_t)((send_us + 60000LL) / 64000LL);
                size_t flen = build_twcc_rl_small(fb, s0, 8, ref_64ms, (uint8_t)(sec * 20 + f), deltas);
                uint32_t out_bps = 0;
                tailrtc_bwe_on_twcc_feedback(&tr, fb, flen, send_us + 120000LL, &out_bps);
            }
            t_us += 1000000LL;
        }
        CHECK(tr.min_rtt_ms >= 100.0);
        CHECK(tr.target_bps <= 24000000u);
    }

    /* 107 ms WAN (22 Mbps bottleneck, 150 ms buffer): 10 s app-limited 12 Mbps,
     * then sudden 60 Mbps CBR burst for 5 s. */
    wan_sim_res_t wan;
    run_two_phase_link_sim(107.0, 22e6, 150.0, 60000000u,
                           10.0, 12e6, 5.0, 60e6, &wan);

    /* High-capacity 107 ms WAN (50 Mbps): ramps when video demands it */
    wan_sim_res_t wan_hi;
    run_two_phase_link_sim(107.0, 50e6, 150.0, 60000000u,
                           5.0, 12e6, 5.0, 45e6, &wan_hi);

    /* LAN (5 ms RTT, 100 Mbps): fast ramp preserved */
    wan_sim_res_t lan;
    run_two_phase_link_sim(5.0, 100e6, 150.0, 60000000u,
                           4.0, 12e6, 3.0, 60e6, &lan);

    CHECK(wan.phase1_end_target_bps <= 27000000u);
    CHECK(wan.phase2_lost_pkts <= 25u);
    CHECK(wan.phase2_peak_q_ms < 150.0);
    CHECK(wan_hi.phase2_end_target_bps >= 35000000u);
    CHECK(lan.phase1_end_target_bps >= 45000000u);
    CHECK(lan.phase2_end_target_bps >= 50000000u);
}

int main(void)
{
    test_twcc_malformed_and_truncated();
    test_trendline_overuse_and_recovery();
    test_twcc_status_vector_and_loss();
    test_twcc_2bit_vector_signed_deltas_sym3_and_late_arrival();
    test_twcc_wraparound_and_atomic_rejection();
    test_acked_bitrate_250ms_intervals();
    test_idle_alr_jitter_and_had_overuse_decay();
    test_severe_congestion_high_send_low_ack();
    test_reordered_twcc_after_ring_wraparound();
    test_owd_slow_queue_ramp_vs_route_shift();
    test_semi_idle_occluded_space_app_nap();
    test_semi_idle_slow_204_to_200_bottleneck();
    test_initial_rtt_bwe_start();
    test_wan_app_limited_burst_and_lan_ramp();
    printf("test_bwe: PASS\n");
    return 0;
}
