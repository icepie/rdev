#include "tailrtc_internal.h"
#include "test_common.h"

#include <string.h>

typedef struct cap_ctx_s {
    tailrtc_slab_t slab;
    uint32_t cur_idx;
    int count;
    uint8_t pkts[160][1500];
    size_t lens[160];
} cap_ctx_t;

static uint8_t *test_acquire(void *vctx, size_t *out_cap)
{
    cap_ctx_t *c = (cap_ctx_t *)vctx;
    uint8_t *p = tailrtc_slab_acquire_write(&c->slab, &c->cur_idx);
    CHECK(p != NULL);
    CHECK(((uintptr_t)p % 4u) == 0u);
    *out_cap = TAILRTC_SLAB_SLOT_SIZE - 32u;
    return p;
}

static int test_commit(void *vctx, size_t len)
{
    cap_ctx_t *c = (cap_ctx_t *)vctx;
    tailrtc_slab_commit_write(&c->slab, c->cur_idx, (uint16_t)len, 1234ULL);
    uint32_t ridx = 0;
    uint16_t rlen = 0;
    uint64_t renq = 0;
    const uint8_t *p = tailrtc_slab_peek_read(&c->slab, &ridx, &rlen, &renq);
    CHECK(p != NULL && rlen == (uint16_t)len && renq == 1234ULL);
    CHECK(c->count < 160);
    memcpy(c->pkts[c->count], p, rlen);
    c->lens[c->count] = rlen;
    c->count++;
    tailrtc_slab_release_read(&c->slab, ridx);
    return 0;
}

static void test_slab_capacity_drops_and_wraparound(void)
{
    CHECK(TAILRTC_SLAB_SLOTS == 2048u);
    const uint32_t half = TAILRTC_SLAB_SLOTS / 2u;
    tailrtc_slab_t *slab = (tailrtc_slab_t *)calloc(1, sizeof(*slab));
    CHECK(slab != NULL);
    tailrtc_slab_init(slab);
    CHECK(tailrtc_slab_used(slab) == 0u);

    /* Fill all slots */
    for (uint32_t seq = 0; seq < TAILRTC_SLAB_SLOTS; seq++) {
        uint32_t widx = 0;
        uint8_t *buf = tailrtc_slab_acquire_write(slab, &widx);
        CHECK(buf != NULL);
        CHECK(((uintptr_t)buf % 4u) == 0u);
        memcpy(buf, &seq, sizeof(seq));
        tailrtc_slab_commit_write(slab, widx, (uint16_t)sizeof(seq), 1000ULL + seq);
    }
    CHECK(tailrtc_slab_used(slab) == TAILRTC_SLAB_SLOTS);
    CHECK(atomic_load(&slab->drops) == 0u);

    /* Acquisitions past capacity must fail and increment drops */
    uint32_t dummy_idx = 0;
    CHECK(tailrtc_slab_acquire_write(slab, &dummy_idx) == NULL);
    CHECK(tailrtc_slab_acquire_write(slab, &dummy_idx) == NULL);
    CHECK(atomic_load(&slab->drops) == 2u);

    /* Drain first half of slots and verify FIFO order */
    for (uint32_t expected = 0; expected < half; expected++) {
        uint32_t ridx = 0;
        uint16_t rlen = 0;
        uint64_t renq = 0;
        const uint8_t *buf = tailrtc_slab_peek_read(slab, &ridx, &rlen, &renq);
        CHECK(buf != NULL && rlen == sizeof(uint32_t) && renq == 1000ULL + expected);
        uint32_t got = 0;
        memcpy(&got, buf, sizeof(got));
        CHECK(got == expected);
        tailrtc_slab_release_read(slab, ridx);
    }
    CHECK(tailrtc_slab_used(slab) == half);

    /* Enqueue another half across ring wraparound */
    for (uint32_t seq = TAILRTC_SLAB_SLOTS; seq < TAILRTC_SLAB_SLOTS + half; seq++) {
        uint32_t widx = 0;
        uint8_t *buf = tailrtc_slab_acquire_write(slab, &widx);
        CHECK(buf != NULL);
        CHECK(((uintptr_t)buf % 4u) == 0u);
        memcpy(buf, &seq, sizeof(seq));
        tailrtc_slab_commit_write(slab, widx, (uint16_t)sizeof(seq), 1000ULL + seq);
    }
    CHECK(tailrtc_slab_used(slab) == TAILRTC_SLAB_SLOTS);
    CHECK(atomic_load(&slab->drops) == 2u);
    CHECK(tailrtc_slab_acquire_write(slab, &dummy_idx) == NULL);
    CHECK(atomic_load(&slab->drops) == 3u);

    /* Drain all remaining slots and verify exact wraparound ordering */
    for (uint32_t expected = half; expected < TAILRTC_SLAB_SLOTS + half; expected++) {
        uint32_t ridx = 0;
        uint16_t rlen = 0;
        uint64_t renq = 0;
        const uint8_t *buf = tailrtc_slab_peek_read(slab, &ridx, &rlen, &renq);
        CHECK(buf != NULL && rlen == sizeof(uint32_t) && renq == 1000ULL + expected);
        uint32_t got = 0;
        memcpy(&got, buf, sizeof(got));
        CHECK(got == expected);
        tailrtc_slab_release_read(slab, ridx);
    }
    CHECK(tailrtc_slab_used(slab) == 0u);

    uint32_t ridx = 0;
    uint16_t rlen = 0;
    CHECK(tailrtc_slab_peek_read(slab, &ridx, &rlen, NULL) == NULL);
    free(slab);
}

static void test_h264_and_h265_packetization(void)
{
    tailrtc_rtp_sender_t sender;
    tailrtc_rtp_sender_init(&sender, 0xAABBCCDDu, 104, 1180);

    cap_ctx_t *cap = (cap_ctx_t *)calloc(1, sizeof(*cap));
    CHECK(cap != NULL);
    tailrtc_slab_init(&cap->slab);

    /* 1. Keyframe with SPS+PPS + large IDR NAL (3000 bytes -> STAP-A + 3 FU-A packets) */
    uint8_t sps[16];
    uint8_t pps[8];
    memset(sps, 0x42, sizeof(sps));
    sps[0] = 0x47; /* NRI=2 (0x40), type=7 (SPS) */
    memset(pps, 0x24, sizeof(pps));
    pps[0] = 0x28; /* NRI=1 (0x20), type=8 (PPS) */

    uint8_t avcc_idr[4 + 3000];
    avcc_idr[0] = 0; avcc_idr[1] = 0; avcc_idr[2] = (uint8_t)(3000 >> 8); avcc_idr[3] = (uint8_t)(3000 & 0xFF);
    avcc_idr[4] = 0x65; /* IDR slice */
    for (size_t i = 1; i < 3000; i++) {
        avcc_idr[4 + i] = (uint8_t)(i & 0xFF);
    }

    int pkts = tailrtc_h264_packetize_frame(
        &sender, avcc_idr, sizeof(avcc_idr), 1, 90000, 1,
        sps, sizeof(sps), pps, sizeof(pps),
        test_acquire, test_commit, cap);
    CHECK(pkts == 4); /* 1 STAP-A + 3 FU-A (2999 / 1178 = 3) */
    CHECK(cap->count == 4);

    /* Packet 0: STAP-A, M=0, NRI=max(2,1)=2 -> 0x40|24 = 0x58 (NOT 0x78) */
    CHECK((cap->pkts[0][1] & 0x80) == 0);
    CHECK((cap->pkts[0][1] & 0x7F) == 104);
    CHECK(cap->pkts[0][12] == (0x40u | 24u));

    /* Packet 1..3: FU-A */
    CHECK((cap->pkts[1][12] & 0x1F) == 28 && (cap->pkts[1][13] & 0xE0) == 0x80 && (cap->pkts[1][13] & 0x1F) == 5);
    CHECK((cap->pkts[2][1] & 0x80) == 0 && (cap->pkts[2][13] & 0xC0) == 0x00);
    CHECK((cap->pkts[3][1] & 0x80) == 0x80 && (cap->pkts[3][13] & 0xC0) == 0x40);

    /* 2. AVCC frame whose first NAL is 300 bytes (header 00 00 01 2C) — must NOT be misclassified as Annex B! */
    uint8_t avcc_300[4 + 300];
    avcc_300[0] = 0x00; avcc_300[1] = 0x00; avcc_300[2] = 0x01; avcc_300[3] = 0x2C;
    avcc_300[4] = 0x41;
    memset(avcc_300 + 5, 0x55, 299);
    cap->count = 0;
    pkts = tailrtc_h264_packetize_frame(
        &sender, avcc_300, sizeof(avcc_300), 1, 91000, 0,
        NULL, 0, NULL, 0, test_acquire, test_commit, cap);
    CHECK(pkts == 1 && cap->count == 1);
    CHECK(cap->lens[0] == 12u + 300u);
    CHECK(cap->pkts[0][12] == 0x41u);

    /* 3. AVCC frame whose first NAL is 1 byte (header 00 00 00 01) — must NOT be misclassified as Annex B! */
    uint8_t avcc_1[4 + 1 + 4 + 10];
    avcc_1[0] = 0; avcc_1[1] = 0; avcc_1[2] = 0; avcc_1[3] = 1;
    avcc_1[4] = 0x09; /* 1-byte AUD */
    avcc_1[5] = 0; avcc_1[6] = 0; avcc_1[7] = 0; avcc_1[8] = 10;
    avcc_1[9] = 0x41;
    memset(avcc_1 + 10, 0x77, 9);
    cap->count = 0;
    pkts = tailrtc_h264_packetize_frame(
        &sender, avcc_1, sizeof(avcc_1), 1, 92000, 0,
        NULL, 0, NULL, 0, test_acquire, test_commit, cap);
    CHECK(pkts == 2 && cap->count == 2);
    CHECK(cap->lens[0] == 12u + 1u && cap->pkts[0][12] == 0x09u && (cap->pkts[0][1] & 0x80) == 0);
    CHECK(cap->lens[1] == 12u + 10u && cap->pkts[1][12] == 0x41u && (cap->pkts[1][1] & 0x80) == 0x80);

    /* 4. Adversarial AVCC: 0xFFFFFFFF length & truncated length */
    uint8_t avcc_overflow[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0x41, 0x00, 0x00, 0x00};
    cap->count = 0;
    pkts = tailrtc_h264_packetize_frame(
        &sender, avcc_overflow, sizeof(avcc_overflow), 1, 92500, 0,
        NULL, 0, NULL, 0, test_acquire, test_commit, cap);
    CHECK(pkts == 0 && cap->count == 0);

    uint8_t avcc_trunc[8] = {0x00, 0x00, 0x01, 0x00, 0x41, 0x00, 0x00, 0x00};
    cap->count = 0;
    pkts = tailrtc_h264_packetize_frame(
        &sender, avcc_trunc, sizeof(avcc_trunc), 1, 92600, 0,
        NULL, 0, NULL, 0, test_acquire, test_commit, cap);
    CHECK(pkts == 0 && cap->count == 0);

    /* 5. >64 NALs in a single AVCC frame (100 NALs) */
    uint8_t many_nals[100 * (4 + 4)];
    for (int i = 0; i < 100; i++) {
        size_t o = (size_t)i * 8u;
        many_nals[o + 0] = 0; many_nals[o + 1] = 0; many_nals[o + 2] = 0; many_nals[o + 3] = 4;
        many_nals[o + 4] = 0x41; many_nals[o + 5] = (uint8_t)i; many_nals[o + 6] = 0xAA; many_nals[o + 7] = 0xBB;
    }
    cap->count = 0;
    pkts = tailrtc_h264_packetize_frame(
        &sender, many_nals, sizeof(many_nals), 1, 93000, 0,
        NULL, 0, NULL, 0, test_acquire, test_commit, cap);
    CHECK(pkts == 100 && cap->count == 100);
    for (int i = 0; i < 99; i++) {
        CHECK((cap->pkts[i][1] & 0x80) == 0);
    }
    CHECK((cap->pkts[99][1] & 0x80) == 0x80);

    /* 6. Small P-frame in Annex B + playout-delay RTP header extension (id=5) */
    tailrtc_rtp_sender_set_playout_delay(&sender, 5);
    uint8_t annexb_p[4 + 200];
    annexb_p[0] = 0; annexb_p[1] = 0; annexb_p[2] = 0; annexb_p[3] = 1;
    annexb_p[4] = 0x41;
    memset(annexb_p + 5, 0xAA, 199);

    cap->count = 0;
    pkts = tailrtc_h264_packetize_frame(
        &sender, annexb_p, sizeof(annexb_p), 0, 94000, 0,
        NULL, 0, NULL, 0, test_acquire, test_commit, cap);
    CHECK(pkts == 1 && cap->count == 1);
    CHECK(cap->pkts[0][0] == 0x90u); /* V=2, X=1 */
    CHECK((cap->pkts[0][1] & 0x80) == 0x80); /* M=1 */
    CHECK(cap->pkts[0][12] == 0xBEu && cap->pkts[0][13] == 0xDEu);
    CHECK(cap->pkts[0][14] == 0x00u && cap->pkts[0][15] == 0x01u);
    CHECK(cap->pkts[0][16] == (uint8_t)((5u << 4) | 2u));
    CHECK(cap->pkts[0][17] == 0x00u && cap->pkts[0][18] == 0x00u && cap->pkts[0][19] == 0x00u);
    CHECK(cap->pkts[0][20] == 0x41u);
    CHECK(cap->lens[0] == 20u + 200u);

    /* 7. RTCP SR build (with RFC 3550 §6.4.1 clock extrapolation) + PLI/FIR validation */
    sender.last_rtp_mono_ms = 10000ULL;
    uint8_t sr[64];
    int sr_len = tailrtc_rtcp_build_sr(&sender, 1700000000000000ULL, 10500ULL, sr, sizeof(sr));
    CHECK(sr_len == 28 && sr[1] == 200);
    uint32_t sr_rtp_ts = ((uint32_t)sr[16] << 24) | ((uint32_t)sr[17] << 16) |
                         ((uint32_t)sr[18] << 8)  | (uint32_t)sr[19];
    CHECK(sr_rtp_ts == (uint32_t)(94000u + 500u * 90u));

    tailrtc_rtcp_fir_state_t fir_state;
    memset(&fir_state, 0, sizeof(fir_state));
    tailrtc_rtcp_events_t ev;

    /* Truncated RTCP must not crash or trigger events */
    uint8_t trunc_rtcp[6] = {0x81, 206, 0x00, 0x02, 0x00, 0x00};
    tailrtc_rtcp_parse_compound(trunc_rtcp, sizeof(trunc_rtcp), 0xAABBCCDDu, 1700000000000000ULL, &fir_state, &ev);
    CHECK(ev.got_pli == 0 && ev.got_fir == 0 && ev.got_rr == 0);

    /* PLI + FIR for WRONG SSRC must be ignored */
    uint8_t fb_wrong[32] = {
        0x81, 206, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x11, 0x22, 0x33, 0x44,
        0x84, 206, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x11, 0x22, 0x33, 0x44,
        0x11, 0x22, 0x33, 0x44, 0x01, 0x00, 0x00, 0x00
    };
    tailrtc_rtcp_parse_compound(fb_wrong, sizeof(fb_wrong), 0xAABBCCDDu, 1700000000000000ULL, &fir_state, &ev);
    CHECK(ev.got_pli == 0 && ev.got_fir == 0);

    /* PLI + FIR for matching SSRC: first FIR (seq=1) accepted */
    uint8_t fb_ok[32] = {
        0x81, 206, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0xAA, 0xBB, 0xCC, 0xDD,
        0x84, 206, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0xAA, 0xBB, 0xCC, 0xDD,
        0xAA, 0xBB, 0xCC, 0xDD, 0x01, 0x00, 0x00, 0x00
    };
    tailrtc_rtcp_parse_compound(fb_ok, sizeof(fb_ok), 0xAABBCCDDu, 1700000000000000ULL, &fir_state, &ev);
    CHECK(ev.got_pli == 1 && ev.got_fir == 1);

    /* Duplicate FIR with same seq=1 must be deduplicated */
    tailrtc_rtcp_parse_compound(fb_ok + 12, 20, 0xAABBCCDDu, 1700000000000000ULL, &fir_state, &ev);
    CHECK(ev.got_fir == 0);

    /* Next FIR with seq=2 must be accepted */
    fb_ok[28] = 0x02;
    tailrtc_rtcp_parse_compound(fb_ok + 12, 20, 0xAABBCCDDu, 1700000000000000ULL, &fir_state, &ev);
    CHECK(ev.got_fir == 1);

    /* 8. Full 1024-slot slab capacity, drops, and wraparound FIFO ordering */
    test_slab_capacity_drops_and_wraparound();

    /* 9. M2: Multi-extmap (playout-delay + TWCC), HEVC RFC 7798 AP + FU, NACK parser & RTX builder */
    tailrtc_rtp_sender_t hevc_sender;
    tailrtc_rtp_sender_init(&hevc_sender, 0xCAFEBABEu, 108, 1180);
    tailrtc_rtp_sender_set_playout_delay(&hevc_sender, 5);
    tailrtc_rtp_sender_set_twcc(&hevc_sender, 3);
    CHECK(tailrtc_rtp_sender_header_len(&hevc_sender) == 24u);
    CHECK(tailrtc_rtp_sender_twcc_offset(&hevc_sender) == 21u);

    uint8_t vps[12] = {0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00};
    uint8_t hsps[10] = {0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90};
    uint8_t hpps[8] = {0x44, 0x01, 0xC1, 0x72, 0xB4, 0x62, 0x40, 0x00};

    uint8_t hvcc_idr[4 + 2600];
    hvcc_idr[0] = 0; hvcc_idr[1] = 0; hvcc_idr[2] = (uint8_t)(2600 >> 8); hvcc_idr[3] = (uint8_t)(2600 & 0xFF);
    hvcc_idr[4] = (uint8_t)(19u << 1); /* IDR_W_RADL = 19 */
    hvcc_idr[5] = 0x01u;               /* TID = 1 */
    for (size_t i = 2; i < 2600; i++) {
        hvcc_idr[4 + i] = (uint8_t)(i & 0xFF);
    }

    cap->count = 0;
    pkts = tailrtc_h265_packetize_frame(
        &hevc_sender, hvcc_idr, sizeof(hvcc_idr), 1, 180000, 1,
        vps, sizeof(vps), hsps, sizeof(hsps), hpps, sizeof(hpps),
        test_acquire, test_commit, cap);
    CHECK(pkts == 4 && cap->count == 4); /* 1 AP + 3 FU */

    /* Verify multi-extmap header (12 + 12 = 24 bytes): playout-delay(5) + twcc(3) + 1B pad */
    CHECK(cap->pkts[0][0] == 0x90u);
    CHECK(cap->pkts[0][12] == 0xBEu && cap->pkts[0][13] == 0xDEu);
    CHECK(cap->pkts[0][14] == 0x00u && cap->pkts[0][15] == 0x02u); /* 2 words */
    CHECK(cap->pkts[0][16] == (uint8_t)((5u << 4) | 2u));
    CHECK(cap->pkts[0][20] == (uint8_t)((3u << 4) | 1u));
    CHECK(cap->pkts[0][23] == 0x00u);

    /* Packet 0: HEVC AP (Type=48 -> 0x60, TID=1) */
    CHECK(((cap->pkts[0][24] >> 1) & 0x3Fu) == 48u);
    CHECK((cap->pkts[0][25] & 0x07u) == 1u);
    CHECK((cap->pkts[0][1] & 0x80u) == 0u);

    /* Packet 1..3: HEVC FU (Type=49 -> 0x62, FU hdr S/E + FuType=19) */
    CHECK(((cap->pkts[1][24] >> 1) & 0x3Fu) == 49u && (cap->pkts[1][25] & 0x07u) == 1u);
    CHECK(((cap->pkts[2][24] >> 1) & 0x3Fu) == 49u && (cap->pkts[2][25] & 0x07u) == 1u);
    CHECK(((cap->pkts[3][24] >> 1) & 0x3Fu) == 49u && (cap->pkts[3][25] & 0x07u) == 1u);
    CHECK(cap->pkts[1][26] == (0x80u | 19u));
    CHECK(cap->pkts[2][26] == 19u && (cap->pkts[2][1] & 0x80u) == 0u);
    CHECK(cap->pkts[3][26] == (0x40u | 19u) && (cap->pkts[3][1] & 0x80u) == 0x80u);

    /* Reassemble HEVC FU fragment bodies (skipping 24-byte RTP hdr + 2-byte PayloadHdr + 1-byte FU hdr)
     * and verify byte-for-byte match against original 2600-byte IDR NAL payload (after 2-byte NAL hdr). */
    uint8_t hevc_reassembled[2600];
    size_t hevc_reassembled_len = 0;
    for (int p = 1; p <= 3; p++) {
        CHECK(cap->lens[p] > 27u);
        size_t frag_len = cap->lens[p] - 27u;
        CHECK(hevc_reassembled_len + frag_len <= sizeof(hevc_reassembled));
        memcpy(hevc_reassembled + hevc_reassembled_len, cap->pkts[p] + 27u, frag_len);
        hevc_reassembled_len += frag_len;
    }
    CHECK(hevc_reassembled_len == 2600u - 2u);
    CHECK(memcmp(hevc_reassembled, hvcc_idr + 4u + 2u, 2600u - 2u) == 0);

    /* Build RFC 4588 RTX packet from Packet 1 and verify OSN + RTX PT + SSRC + TWCC stamp */
    uint8_t rtx_out[1500];
    size_t orig_hdr = 24u;
    size_t orig_pay = cap->lens[1] - orig_hdr;
    int rtx_len = tailrtc_rtp_build_rtx_packet(
        cap->pkts[1], orig_hdr, orig_pay, 109u, 0xDEADBEEFu, 42u, 21u, 0x1234u,
        rtx_out, sizeof(rtx_out));
    CHECK(rtx_len == (int)(orig_hdr + 2u + orig_pay));
    CHECK((rtx_out[1] & 0x7Fu) == 109u);
    CHECK(rtx_out[2] == 0x00u && rtx_out[3] == 42u);
    CHECK(rtx_out[8] == 0xDEu && rtx_out[9] == 0xADu && rtx_out[10] == 0xBEu && rtx_out[11] == 0xEFu);
    CHECK(rtx_out[21] == 0x12u && rtx_out[22] == 0x34u); /* stamped TWCC seq */
    CHECK(rtx_out[24] == cap->pkts[1][2] && rtx_out[25] == cap->pkts[1][3]); /* OSN == orig seq */
    CHECK(memcmp(rtx_out + 26, cap->pkts[1] + 24, orig_pay) == 0);

    /* RTCP Generic NACK (PT=205, FMT=1) parsing: PID=500, BLP=0x0005 -> seqs 500, 501, 503 */
    uint8_t nack_pkt[16] = {
        0x81, 205, 0x00, 0x03,
        0x00, 0x00, 0x00, 0x01,
        0xCA, 0xFE, 0xBA, 0xBE,
        0x01, 0xF4, 0x00, 0x05
    };
    tailrtc_rtcp_parse_compound(nack_pkt, sizeof(nack_pkt), 0xCAFEBABEu, 1700000000000000ULL, &fir_state, &ev);
    CHECK(ev.got_nack == 1);
    CHECK(ev.nack_seq_count == 3u);
    CHECK(ev.nack_seqs[0] == 500u && ev.nack_seqs[1] == 501u && ev.nack_seqs[2] == 503u);

    /* 10. Adversarial NACK: PID=0xFFFF wraparound + >256 seq cap */
    uint8_t nack_wrap[16] = {
        0x81, 205, 0x00, 0x03,
        0x00, 0x00, 0x00, 0x01,
        0xCA, 0xFE, 0xBA, 0xBE,
        0xFF, 0xFF, 0x00, 0x05 /* PID=0xFFFF, bit0=0x0000, bit2=0x0002 */
    };
    tailrtc_rtcp_parse_compound(nack_wrap, sizeof(nack_wrap), 0xCAFEBABEu, 1700000000000000ULL, &fir_state, &ev);
    CHECK(ev.got_nack == 1 && ev.nack_seq_count == 3u);
    CHECK(ev.nack_seqs[0] == 0xFFFFu && ev.nack_seqs[1] == 0x0000u && ev.nack_seqs[2] == 0x0002u);

    /* >256 seq cap: 20 FCI entries * 17 seqs = 340 seqs -> capped at TAILRTC_MAX_NACK_SEQS (256) */
    uint8_t nack_huge[12 + 20 * 4];
    memset(nack_huge, 0, sizeof(nack_huge));
    nack_huge[0] = 0x81u;
    nack_huge[1] = 205u;
    uint16_t huge_words = (uint16_t)((sizeof(nack_huge) / 4u) - 1u);
    nack_huge[2] = (uint8_t)(huge_words >> 8);
    nack_huge[3] = (uint8_t)(huge_words & 0xFFu);
    nack_huge[8] = 0xCAu; nack_huge[9] = 0xFEu; nack_huge[10] = 0xBAu; nack_huge[11] = 0xBEu;
    for (size_t i = 0; i < 20u; i++) {
        uint16_t pid = (uint16_t)(i * 20u);
        nack_huge[12u + i * 4u + 0u] = (uint8_t)(pid >> 8);
        nack_huge[12u + i * 4u + 1u] = (uint8_t)(pid & 0xFFu);
        nack_huge[12u + i * 4u + 2u] = 0xFFu;
        nack_huge[12u + i * 4u + 3u] = 0xFFu;
    }
    tailrtc_rtcp_parse_compound(nack_huge, sizeof(nack_huge), 0xCAFEBABEu, 1700000000000000ULL, &fir_state, &ev);
    CHECK(ev.got_nack == 1 && ev.nack_seq_count == TAILRTC_MAX_NACK_SEQS);

    /* 11. Adversarial RTX: out_cap too small & orig_hdr_len < 12 rejected */
    CHECK(tailrtc_rtp_build_rtx_packet(
        cap->pkts[1], orig_hdr, orig_pay, 109u, 0xDEADBEEFu, 42u, 21u, 0x1234u,
        rtx_out, orig_hdr + 2u + orig_pay - 1u) < 0);
    CHECK(tailrtc_rtp_build_rtx_packet(
        cap->pkts[1], 8u, orig_pay, 109u, 0xDEADBEEFu, 42u, 21u, 0x1234u,
        rtx_out, sizeof(rtx_out)) < 0);

    /* 12. Adversarial HEVC: 1-byte and 2-byte NALs + oversized parameter-set fallback */
    uint8_t hevc_tiny[4 + 1 + 4 + 2];
    hevc_tiny[0] = 0; hevc_tiny[1] = 0; hevc_tiny[2] = 0; hevc_tiny[3] = 1;
    hevc_tiny[4] = 0x46; /* 1-byte NAL */
    hevc_tiny[5] = 0; hevc_tiny[6] = 0; hevc_tiny[7] = 0; hevc_tiny[8] = 2;
    hevc_tiny[9] = 0x02; hevc_tiny[10] = 0x01; /* 2-byte NAL */
    cap->count = 0;
    pkts = tailrtc_h265_packetize_frame(
        &hevc_sender, hevc_tiny, sizeof(hevc_tiny), 1, 181000, 0,
        NULL, 0, NULL, 0, NULL, 0,
        test_acquire, test_commit, cap);
    CHECK(pkts == 2 && cap->count == 2);
    CHECK(cap->lens[0] == 24u + 1u && (cap->pkts[0][1] & 0x80u) == 0u);
    CHECK(cap->lens[1] == 24u + 2u && (cap->pkts[1][1] & 0x80u) == 0x80u);

    /* Oversized VPS+SPS+PPS (> max_pay) must fall back from AP to 3 separate single-NAL packets */
    uint8_t big_vps[500], big_sps[500], big_pps[500];
    memset(big_vps, 0x40, sizeof(big_vps)); big_vps[1] = 0x01;
    memset(big_sps, 0x42, sizeof(big_sps)); big_sps[1] = 0x01;
    memset(big_pps, 0x44, sizeof(big_pps)); big_pps[1] = 0x01;
    uint8_t small_idr[4 + 16];
    small_idr[0] = 0; small_idr[1] = 0; small_idr[2] = 0; small_idr[3] = 16;
    small_idr[4] = (uint8_t)(19u << 1); small_idr[5] = 0x01u;
    memset(small_idr + 6, 0x99, 14);
    cap->count = 0;
    pkts = tailrtc_h265_packetize_frame(
        &hevc_sender, small_idr, sizeof(small_idr), 1, 182000, 1,
        big_vps, sizeof(big_vps), big_sps, sizeof(big_sps), big_pps, sizeof(big_pps),
        test_acquire, test_commit, cap);
    CHECK(pkts == 4 && cap->count == 4); /* 3 separate param-set NALs + 1 IDR */
    CHECK(cap->lens[0] == 24u + 500u && cap->pkts[0][24] == 0x40u);
    CHECK(cap->lens[1] == 24u + 500u && cap->pkts[1][24] == 0x42u);
    CHECK(cap->lens[2] == 24u + 500u && cap->pkts[2][24] == 0x44u);
    CHECK(cap->lens[3] == 24u + 16u && (cap->pkts[3][1] & 0x80u) == 0x80u);

    free(cap);
}

typedef struct slab_cb_state_s {
    int kf_count;
    int bitrate_count;
    uint32_t last_bitrate_bps;
} slab_cb_state_t;

static void test_on_kf(void *ud)
{
    slab_cb_state_t *st = (slab_cb_state_t *)ud;
    st->kf_count++;
}

static void test_on_bitrate(void *ud, uint32_t bps)
{
    slab_cb_state_t *st = (slab_cb_state_t *)ud;
    st->bitrate_count++;
    st->last_bitrate_bps = bps;
}

static tailrtc_t *alloc_test_rtc(slab_cb_state_t *cb)
{
    tailrtc_t *rtc = (tailrtc_t *)calloc(1, sizeof(*rtc));
    CHECK(rtc != NULL);
    rtc->sock = TAILRTC_INVALID_SOCK;
#if defined(_WIN32)
    rtc->wake_sock = TAILRTC_INVALID_SOCK;
#else
    rtc->wake_pipe[0] = -1;
    rtc->wake_pipe[1] = -1;
#endif
    tailrtc_mutex_init(&rtc->send_lock);
    tailrtc_mutex_init(&rtc->stats_lock);
    tailrtc_slab_init(&rtc->tx_slab);
    tailrtc_rtp_sender_init(&rtc->rtp_sender, 0x11223344u, 96u, 1180u);
    rtc->config.user_data = cb;
    rtc->config.on_request_keyframe = test_on_kf;
    rtc->config.on_target_bitrate = test_on_bitrate;
    rtc->has_remote_addr = 1;
    atomic_store(&rtc->connected, 1);
    atomic_store(&rtc->video_enabled, 1);
    atomic_store(&rtc->srtp, (tailrtc_srtp_t *)(uintptr_t)0x1);
    rtc->bwe.min_bps = 300000u;
    rtc->bwe.max_bps = 25000000u;
    rtc->bwe.target_bps = 20000000u;
    rtc->bwe.delay_target_bps = 20000000u;
    rtc->bwe.loss_target_bps = 20000000u;
    return rtc;
}

static void free_test_rtc(tailrtc_t *rtc)
{
    tailrtc_mutex_destroy(&rtc->send_lock);
    tailrtc_mutex_destroy(&rtc->stats_lock);
    free(rtc);
}

static void test_exact_packet_count_and_atomic_admission(void)
{
    slab_cb_state_t cb;
    memset(&cb, 0, sizeof(cb));
    tailrtc_t *rtc = alloc_test_rtc(&cb);

    /* Ten 1200-byte Annex-B H.264 NALs -> 2 packets per NAL = 20 packets */
    const size_t nal_cnt = 10u;
    const size_t nal_size = 1200u;
    const size_t frame_len = nal_cnt * (4u + nal_size);
    uint8_t *buf = (uint8_t *)calloc(1, frame_len);
    CHECK(buf != NULL);
    for (size_t i = 0; i < nal_cnt; i++) {
        uint8_t *p = buf + i * (4u + nal_size);
        p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 1;
        p[4] = 0x41u;
        memset(p + 5, (int)(0x10u + i), nal_size - 1u);
    }

    tailrtc_video_frame_t vf;
    memset(&vf, 0, sizeof(vf));
    vf.codec = TAILRTC_CODEC_H264;
    vf.data = buf;
    vf.len = frame_len;
    vf.is_avcc = 0;
    vf.rtp_timestamp_90khz = 90000u;
    vf.is_keyframe = 0;

    CHECK(tailrtc_video_frame_packet_count(&rtc->rtp_sender, &vf) == 20u);

    /* Pre-fill slab leaving only 19 free slots; 20-packet frame must fail atomically */
    for (uint32_t i = 0; i < TAILRTC_SLAB_SLOTS - 19u; i++) {
        uint32_t widx = 0;
        uint8_t *slot = tailrtc_slab_acquire_write(&rtc->tx_slab, &widx);
        CHECK(slot != NULL);
        tailrtc_slab_commit_write(&rtc->tx_slab, widx, 12u, 1000ULL);
    }
    uint16_t seq_before = rtc->rtp_sender.seq;
    CHECK(tailrtc_send_video_frame_ex(rtc, &vf) == -1);
    CHECK(tailrtc_slab_used(&rtc->tx_slab) == TAILRTC_SLAB_SLOTS - 19u);
    CHECK(rtc->rtp_sender.seq == seq_before);
    CHECK(atomic_load(&rtc->slab_kf_pending) == 1);

    /* Free 1 slot (20 free) and verify all 20 packets enqueue cleanly */
    uint32_t ridx = 0;
    CHECK(tailrtc_slab_peek_slot(&rtc->tx_slab, &ridx) != NULL);
    tailrtc_slab_release_read(&rtc->tx_slab, ridx);
    CHECK(tailrtc_send_video_frame_ex(rtc, &vf) == 20);
    CHECK(tailrtc_slab_used(&rtc->tx_slab) == TAILRTC_SLAB_SLOTS);

    free(buf);
    free_test_rtc(rtc);
}

static void test_oversized_frame_triggers_bitrate_stepdown(void)
{
    slab_cb_state_t cb;
    memset(&cb, 0, sizeof(cb));
    tailrtc_t *rtc = alloc_test_rtc(&cb);

    /* Single Annex-B NAL exceeding TAILRTC_SLAB_SLOTS packets */
    const size_t nal_size = (size_t)(TAILRTC_SLAB_SLOTS + 10u) * 1180u;
    uint8_t *buf = (uint8_t *)calloc(1, 4u + nal_size);
    CHECK(buf != NULL);
    buf[0] = 0; buf[1] = 0; buf[2] = 0; buf[3] = 1;
    buf[4] = 0x65u;

    tailrtc_video_frame_t vf;
    memset(&vf, 0, sizeof(vf));
    vf.codec = TAILRTC_CODEC_H264;
    vf.data = buf;
    vf.len = 4u + nal_size;
    vf.is_avcc = 0;
    vf.rtp_timestamp_90khz = 180000u;
    vf.is_keyframe = 1;

    CHECK(tailrtc_video_frame_packet_count(&rtc->rtp_sender, &vf) > TAILRTC_SLAB_SLOTS);
    CHECK(tailrtc_send_video_frame_ex(rtc, &vf) == -1);
    CHECK(tailrtc_slab_used(&rtc->tx_slab) == 0u);
    CHECK(atomic_load(&rtc->slab_oversized_stepdown) == 1);
    CHECK(atomic_load(&rtc->slab_kf_pending) == 1);

    CHECK(tailrtc_drain_tx_slab(rtc) == 0);
    CHECK(cb.bitrate_count == 1);
    CHECK(cb.last_bitrate_bps == 15000000u);
    CHECK(rtc->bwe.target_bps == 15000000u);
    CHECK(cb.kf_count == 1);
    CHECK(atomic_load(&rtc->slab_oversized_stepdown) == 0);
    CHECK(atomic_load(&rtc->slab_kf_pending) == 0);

    free(buf);
    free_test_rtc(rtc);
}

static void test_slab_recovery_retries_after_debounce(void)
{
    slab_cb_state_t cb;
    memset(&cb, 0, sizeof(cb));
    tailrtc_t *rtc = alloc_test_rtc(&cb);

    uint64_t now = tailrtc_now_ms();
    atomic_store(&rtc->last_kf_req_ms, now == 0 ? 1ULL : now);
    atomic_store(&rtc->slab_kf_pending, 1);

    /* Within 300 ms debounce window: callback suppressed, pending flag preserved */
    CHECK(tailrtc_drain_tx_slab(rtc) == 0);
    CHECK(cb.kf_count == 0);
    CHECK(atomic_load(&rtc->slab_kf_pending) == 1);

    /* After 300 ms debounce window expires: callback fires and pending flag clears */
    uint64_t expired = (now > 350ULL) ? (now - 350ULL) : 1ULL;
    atomic_store(&rtc->last_kf_req_ms, expired);
    if (now <= 350ULL) {
        atomic_store(&rtc->last_kf_req_ms, 0ULL);
    }
    CHECK(tailrtc_drain_tx_slab(rtc) == 0);
    CHECK(cb.kf_count == 1);
    CHECK(atomic_load(&rtc->slab_kf_pending) == 0);

    free_test_rtc(rtc);
}

static void test_stale_flush_sets_pending_and_retries(void)
{
    slab_cb_state_t cb;
    memset(&cb, 0, sizeof(cb));
    tailrtc_t *rtc = alloc_test_rtc(&cb);

    uint64_t now = tailrtc_now_ms();
    atomic_store(&rtc->last_kf_req_ms, now == 0 ? 1ULL : now);
    rtc->pacer_tokens_bytes = -1000.0;
    rtc->pacer_last_us = tailrtc_now_us();

    uint32_t widx = 0;
    uint8_t *slot = tailrtc_slab_acquire_write(&rtc->tx_slab, &widx);
    CHECK(slot != NULL);
    memset(slot, 0, 20u);
    tailrtc_slab_commit_write(&rtc->tx_slab, widx, 20u, (now > 400ULL) ? (now - 400ULL) : 1ULL);

    CHECK(tailrtc_drain_tx_slab(rtc) == 0);
    CHECK(tailrtc_slab_used(&rtc->tx_slab) == 0u);
    CHECK(cb.kf_count == 0);
    CHECK(atomic_load(&rtc->slab_kf_pending) == 1);

    atomic_store(&rtc->last_kf_req_ms, 0ULL);
    CHECK(tailrtc_drain_tx_slab(rtc) == 0);
    CHECK(cb.kf_count == 1);
    CHECK(atomic_load(&rtc->slab_kf_pending) == 0);

    free_test_rtc(rtc);
}

static void parse_wire_playout_delay(const uint8_t *pkt, size_t len, uint8_t ext_id,
                                     unsigned *out_min_10ms, unsigned *out_max_10ms)
{
    CHECK(len >= 16u);
    CHECK((pkt[0] & 0x10u) != 0u);
    CHECK(pkt[12] == 0xBEu && pkt[13] == 0xDEu);
    size_t ext_bytes = (size_t)(((uint16_t)pkt[14] << 8) | pkt[15]) * 4u;
    CHECK(16u + ext_bytes <= len);
    size_t pos = 16u;
    size_t end = 16u + ext_bytes;
    int found = 0;
    while (pos < end) {
        if (pkt[pos] == 0x00u) {
            pos++;
            continue;
        }
        uint8_t id = (uint8_t)(pkt[pos] >> 4);
        size_t elen = (size_t)(pkt[pos] & 0x0Fu) + 1u;
        pos++;
        CHECK(pos + elen <= end);
        if (id == ext_id) {
            CHECK(elen == 3u);
            *out_min_10ms = ((unsigned)pkt[pos] << 4) | ((unsigned)pkt[pos + 1u] >> 4);
            *out_max_10ms = (((unsigned)pkt[pos + 1u] & 0x0Fu) << 8) | (unsigned)pkt[pos + 2u];
            found = 1;
            break;
        }
        pos += elen;
    }
    CHECK(found == 1);
}

static void test_playout_delay_rtt_wire_extension(void)
{
    tailrtc_rtp_sender_t sender;
    tailrtc_rtp_sender_init(&sender, 0x12345678u, 104u, 1180u);
    tailrtc_rtp_sender_set_playout_delay(&sender, 5u);

    cap_ctx_t *cap = (cap_ctx_t *)calloc(1, sizeof(*cap));
    CHECK(cap != NULL);
    tailrtc_slab_init(&cap->slab);

    uint8_t frame[4 + 32];
    frame[0] = 0; frame[1] = 0; frame[2] = 0; frame[3] = 1;
    frame[4] = 0x41u;
    memset(frame + 5, 0x5Au, 31u);

    const double rtts[3] = {1.5, 8.0, 45.0};
    const unsigned exp_min[3] = {0u, 0u, 0u};
    const unsigned exp_max[3] = {0u, 2u, 10u};

    for (int i = 0; i < 3; i++) {
        tailrtc_rtp_sender_update_playout_delay(&sender, rtts[i]);
        cap->count = 0;
        int pkts = tailrtc_h264_packetize_frame(
            &sender, frame, sizeof(frame), 0, 90000u + (uint32_t)i * 3000u, 0,
            NULL, 0, NULL, 0, test_acquire, test_commit, cap);
        CHECK(pkts == 1 && cap->count == 1);
        unsigned min_10ms = 999u, max_10ms = 999u;
        parse_wire_playout_delay(cap->pkts[0], cap->lens[0], 5u, &min_10ms, &max_10ms);
        CHECK(min_10ms == exp_min[i] && max_10ms == exp_max[i]);
    }

    free(cap);
}

int main(void)
{
    test_h264_and_h265_packetization();
    test_exact_packet_count_and_atomic_admission();
    test_oversized_frame_triggers_bitrate_stepdown();
    test_slab_recovery_retries_after_debounce();
    test_stale_flush_sets_pending_and_retries();
    test_playout_delay_rtt_wire_extension();
    printf("test_rtp_packetizer: PASS\n");
    return 0;
}
