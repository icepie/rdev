#include "tailrtc_internal.h"
#include "test_common.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

static void test_sleep_ms(unsigned ms)
{
#if defined(_WIN32)
    Sleep(ms);
#else
    usleep(ms * 1000u);
#endif
}

static void test_set_nonblock(tailrtc_sock_t s)
{
#if defined(_WIN32)
    u_long one = 1;
    CHECK(ioctlsocket(s, FIONBIO, &one) == 0);
#else
    int flags = fcntl(s, F_GETFL, 0);
    CHECK(flags >= 0);
    CHECK(fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0);
#endif
}

static int test_poll_read(tailrtc_sock_t s, int timeout_ms)
{
#if defined(_WIN32)
    WSAPOLLFD pfd = {.fd = s, .events = POLLRDNORM, .revents = 0};
    return (WSAPoll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLRDNORM) != 0);
#else
    struct pollfd pfd = {.fd = s, .events = POLLIN, .revents = 0};
    return (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN) != 0);
#endif
}

static void wr_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFFu); }
static void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)(v & 0xFFu);
}
static void wr_be64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (56 - i * 8)); }

static int build_stun_use_candidate_req(const char *remote_ufrag,
                                        const char *local_ufrag,
                                        const char *remote_pwd,
                                        uint64_t tie_breaker,
                                        const uint8_t tx_id[12],
                                        uint8_t *out,
                                        size_t cap)
{
    char uname[256];
    size_t rlen = strlen(remote_ufrag);
    size_t llen = strlen(local_ufrag);
    CHECK(rlen + 1u + llen < sizeof(uname));
    memcpy(uname, remote_ufrag, rlen);
    uname[rlen] = ':';
    memcpy(uname + rlen + 1u, local_ufrag, llen);
    size_t ulen = rlen + 1u + llen;
    size_t upad = (ulen + 3u) & ~3u;

    /* Header(20) + USERNAME(4+upad) + PRIORITY(8) + ICE-CONTROLLING(12) + USE-CANDIDATE(4) + MI(24) + FP(8) */
    size_t mi_off = 20u + 4u + upad + 8u + 12u + 4u;
    size_t total = mi_off + 24u + 8u;
    CHECK(total <= cap);

    memset(out, 0, total);
    wr_be16(out + 0, 0x0001u);
    wr_be16(out + 2, (uint16_t)(mi_off - 20u + 24u));
    wr_be32(out + 4, 0x2112A442u);
    memcpy(out + 8, tx_id, 12);

    size_t pos = 20u;
    wr_be16(out + pos, 0x0006u);
    wr_be16(out + pos + 2, (uint16_t)ulen);
    memcpy(out + pos + 4, uname, ulen);
    pos += 4u + upad;

    wr_be16(out + pos, 0x0024u);
    wr_be16(out + pos + 2, 4u);
    wr_be32(out + pos + 4, 0x6E0001FFu);
    pos += 8u;

    wr_be16(out + pos, 0x802Au); /* ICE-CONTROLLING */
    wr_be16(out + pos + 2, 8u);
    wr_be64(out + pos + 4, tie_breaker);
    pos += 12u;

    wr_be16(out + pos, 0x0025u); /* USE-CANDIDATE */
    wr_be16(out + pos + 2, 0u);
    pos += 4u;

    uint8_t mi[20];
    CHECK(tailrtc_hmac_sha1((const uint8_t *)remote_pwd, strlen(remote_pwd), out, pos, mi) == 0);
    wr_be16(out + pos, 0x0008u);
    wr_be16(out + pos + 2, 20u);
    memcpy(out + pos + 4, mi, 20u);
    pos += 24u;

    wr_be16(out + 2, (uint16_t)(total - 20u));
    uint32_t fp = tailrtc_crc32(out, pos) ^ 0x5354554Eu;
    wr_be16(out + pos, 0x8028u);
    wr_be16(out + pos + 2, 4u);
    wr_be32(out + pos + 4, fp);
    return (int)total;
}

typedef struct peer_ep_s {
    tailrtc_sock_t sock;
    struct sockaddr_storage srv_addr;
    socklen_t srv_len;
    int is_v6;
    uint16_t port;
} peer_ep_t;

static void init_peer_ep(peer_ep_t *ep, int is_v6, uint16_t server_port)
{
    memset(ep, 0, sizeof(*ep));
    ep->is_v6 = is_v6;
    if (is_v6) {
        ep->sock = socket(AF_INET6, SOCK_DGRAM, 0);
        CHECK(tailrtc_sock_is_valid(ep->sock));
        test_set_nonblock(ep->sock);
        struct sockaddr_in6 a;
        memset(&a, 0, sizeof(a));
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_loopback;
        CHECK(bind(ep->sock, (struct sockaddr *)&a, sizeof(a)) == 0);
        socklen_t alen = sizeof(a);
        CHECK(getsockname(ep->sock, (struct sockaddr *)&a, &alen) == 0);
        ep->port = ntohs(a.sin6_port);

        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&ep->srv_addr;
        s6->sin6_family = AF_INET6;
        s6->sin6_addr = in6addr_loopback;
        s6->sin6_port = htons(server_port);
        ep->srv_len = (socklen_t)sizeof(*s6);
    } else {
        ep->sock = socket(AF_INET, SOCK_DGRAM, 0);
        CHECK(tailrtc_sock_is_valid(ep->sock));
        test_set_nonblock(ep->sock);
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(ep->sock, (struct sockaddr *)&a, sizeof(a)) == 0);
        socklen_t alen = sizeof(a);
        CHECK(getsockname(ep->sock, (struct sockaddr *)&a, &alen) == 0);
        ep->port = ntohs(a.sin_port);

        struct sockaddr_in *s4 = (struct sockaddr_in *)&ep->srv_addr;
        s4->sin_family = AF_INET;
        s4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        s4->sin_port = htons(server_port);
        ep->srv_len = (socklen_t)sizeof(*s4);
    }
}

static int peer_dtls_send(void *vctx, const uint8_t *buf, size_t len)
{
    peer_ep_t *ep = (peer_ep_t *)vctx;
    ssize_t n = tailrtc_sendto(ep->sock, buf, len, 0,
                               (const struct sockaddr *)&ep->srv_addr, ep->srv_len);
    return (n < 0) ? -1 : (int)n;
}

static void send_use_candidate(peer_ep_t *ep,
                               const char *srv_ufrag,
                               const char *srv_pwd,
                               const char *peer_ufrag,
                               uint8_t tag)
{
    uint8_t tx[12];
    for (int i = 0; i < 12; i++) {
        tx[i] = (uint8_t)(tag + i);
    }
    uint8_t pkt[256];
    int len = build_stun_use_candidate_req(srv_ufrag, peer_ufrag, srv_pwd, 0x11223344ULL + tag,
                                           tx, pkt, sizeof(pkt));
    CHECK(tailrtc_sendto(ep->sock, pkt, (size_t)len, 0,
                         (const struct sockaddr *)&ep->srv_addr, ep->srv_len) == len);
}

static int parse_answer_field(const char *sdp, const char *prefix, char *out, size_t cap)
{
    const char *p = strstr(sdp, prefix);
    if (!p) return -1;
    p += strlen(prefix);
    size_t i = 0;
    while (p[i] && p[i] != '\r' && p[i] != '\n' && i + 1 < cap) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
    return i > 0 ? 0 : -1;
}

typedef struct cb_state_s {
    _Atomic int connected;
    _Atomic int disconnected;
} cb_state_t;

static void on_connected_cb(void *ud) { atomic_fetch_add(&((cb_state_t *)ud)->connected, 1); }
static void on_disconnected_cb(void *ud) { atomic_fetch_add(&((cb_state_t *)ud)->disconnected, 1); }

typedef struct test_session_s {
    tailrtc_t *rtc;
    cb_state_t cb;
    tailrtc_dtls_t *peer_dtls;
    uint16_t srv_port;
    char srv_ufrag[64];
    char srv_pwd[128];
    char srv_fp[128];
    const char *peer_ufrag;
    const char *peer_pwd;
} test_session_t;

static void start_session(test_session_t *ts, const char *setup_role)
{
    memset(ts, 0, sizeof(*ts));
    atomic_init(&ts->cb.connected, 0);
    atomic_init(&ts->cb.disconnected, 0);
    ts->peer_ufrag = "dspeeruf";
    ts->peer_pwd = "dspeerpassword123456789012";

    tailrtc_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.user_data = &ts->cb;
    cfg.on_connected = on_connected_cb;
    cfg.on_disconnected = on_disconnected_cb;

    ts->rtc = tailrtc_create(&cfg);
    CHECK(ts->rtc != NULL);
    ts->srv_port = tailrtc_local_port(ts->rtc);
    CHECK(ts->srv_port > 0);

    ts->peer_dtls = tailrtc_dtls_create();
    CHECK(ts->peer_dtls != NULL);

    char offer[2048];
    int olen = snprintf(
        offer, sizeof(offer),
        "v=0\r\n"
        "o=- 5001 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 127.0.0.1\r\n"
        "a=ice-ufrag:%s\r\n"
        "a=ice-pwd:%s\r\n"
        "a=fingerprint:sha-256 %s\r\n"
        "a=setup:%s\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640032\r\n",
        ts->peer_ufrag, ts->peer_pwd, tailrtc_dtls_fingerprint(ts->peer_dtls), setup_role);
    CHECK(olen > 0 && (size_t)olen < sizeof(offer));

    const char *host_ips[] = {"127.0.0.1", "::1"};
    char answer[4096];
    CHECK(tailrtc_handle_offer(ts->rtc, offer, host_ips, 2, answer, sizeof(answer)) == 0);
    CHECK(parse_answer_field(answer, "a=ice-ufrag:", ts->srv_ufrag, sizeof(ts->srv_ufrag)) == 0);
    CHECK(parse_answer_field(answer, "a=ice-pwd:", ts->srv_pwd, sizeof(ts->srv_pwd)) == 0);
    CHECK(parse_answer_field(answer, "a=fingerprint:sha-256 ", ts->srv_fp, sizeof(ts->srv_fp)) == 0);
}

/* Wait for and optionally reply to an outbound STUN Binding Request from TailRTC on `ep`. */
static int recv_and_reply_stun_req(test_session_t *ts, peer_ep_t *ep, int reply,
                                   uint8_t *saved_req, size_t *saved_len, int timeout_ms)
{
    uint64_t deadline = tailrtc_now_ms() + (uint64_t)timeout_ms;
    while (tailrtc_now_ms() < deadline) {
        if (!test_poll_read(ep->sock, 10)) continue;
        uint8_t rx[2048];
        for (;;) {
            struct sockaddr_storage from;
            socklen_t flen = sizeof(from);
            ssize_t n = tailrtc_recvfrom(ep->sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &flen);
            if (n <= 0) break;
            if (tailrtc_demux_packet(rx, (size_t)n) == TAILRTC_PKT_STUN && n >= 20 &&
                rx[0] == 0x00u && rx[1] == 0x01u) {
                if (saved_req && saved_len) {
                    memcpy(saved_req, rx, (size_t)n);
                    *saved_len = (size_t)n;
                }
                if (reply) {
                    uint8_t resp[128];
                    int is_req = 0, use_c = 0, is_resp = 0, m_idx = -1, err = 0;
                    int rlen = tailrtc_stun_handle_packet(
                        rx, (size_t)n, (const struct sockaddr *)&from,
                        ts->peer_ufrag, ts->peer_pwd, ts->srv_ufrag, ts->srv_pwd,
                        NULL, 0, resp, sizeof(resp),
                        &is_req, &use_c, &is_resp, &m_idx, &err);
                    CHECK(rlen > 0 && is_req == 1);
                    CHECK(tailrtc_sendto(ep->sock, resp, (size_t)rlen, 0,
                                         (const struct sockaddr *)&ep->srv_addr, ep->srv_len) == rlen);
                }
                return 1;
            }
        }
    }
    return 0;
}

static void send_stun_reply_for_saved(test_session_t *ts, peer_ep_t *ep,
                                      const uint8_t *req, size_t req_len)
{
    uint8_t resp[128];
    int is_req = 0, use_c = 0, is_resp = 0, m_idx = -1, err = 0;
    int rlen = tailrtc_stun_handle_packet(
        req, req_len, (const struct sockaddr *)&ep->srv_addr,
        ts->peer_ufrag, ts->peer_pwd, ts->srv_ufrag, ts->srv_pwd,
        NULL, 0, resp, sizeof(resp),
        &is_req, &use_c, &is_resp, &m_idx, &err);
    CHECK(rlen > 0 && is_req == 1);
    CHECK(tailrtc_sendto(ep->sock, resp, (size_t)rlen, 0,
                         (const struct sockaddr *)&ep->srv_addr, ep->srv_len) == rlen);
}

static void wait_ice_connected(tailrtc_t *rtc)
{
    uint64_t deadline = tailrtc_now_ms() + 3000ULL;
    while (tailrtc_now_ms() < deadline) {
        tailrtc_stats_t st;
        tailrtc_get_stats(rtc, &st);
        if (st.ice_connected) return;
        test_sleep_ms(5);
    }
    CHECK(0 && "timed out waiting for ice_connected");
}

static void complete_dtls_on_ep(test_session_t *ts, peer_ep_t *dtls_ep, int peer_is_server,
                                tailrtc_srtp_keys_t *out_keys)
{
    memset(out_keys, 0, sizeof(*out_keys));
    int peer_done = 0;
    uint64_t deadline = tailrtc_now_ms() + 5000ULL;
    while (tailrtc_now_ms() < deadline &&
           !(peer_done && atomic_load(&ts->cb.connected) == 1)) {
        if (!peer_is_server && !peer_done) {
            int r = tailrtc_dtls_tick(ts->peer_dtls, out_keys);
            CHECK(r >= 0);
            if (r == 1) peer_done = 1;
        }
        if (test_poll_read(dtls_ep->sock, 10)) {
            uint8_t rx[2048];
            for (;;) {
                ssize_t n = tailrtc_recvfrom(dtls_ep->sock, rx, sizeof(rx), 0, NULL, NULL);
                if (n <= 0) break;
                if (tailrtc_demux_packet(rx, (size_t)n) == TAILRTC_PKT_DTLS && !peer_done) {
                    int r = tailrtc_dtls_feed_packet(ts->peer_dtls, rx, (size_t)n, out_keys);
                    CHECK(r >= 0);
                    if (r == 1) peer_done = 1;
                }
            }
        }
        if (peer_is_server && !peer_done) {
            int r = tailrtc_dtls_tick(ts->peer_dtls, out_keys);
            CHECK(r >= 0);
            if (r == 1) peer_done = 1;
        }
    }
    CHECK(peer_done == 1);
    CHECK(atomic_load(&ts->cb.connected) == 1);
    CHECK(atomic_load(&ts->cb.disconnected) == 0);
}

static void assert_video_arrives_on(tailrtc_t *rtc, tailrtc_srtp_t *srtp,
                                    peer_ep_t *expected_ep, uint32_t rtp_ts)
{
    uint8_t sps[8] = {0x67, 0x64, 0x00, 0x32, 0xAC, 0xD9, 0x40, 0x50};
    uint8_t pps[4] = {0x68, 0xEB, 0xEC, 0xB2};
    uint8_t avcc[4 + 64];
    avcc[0] = 0; avcc[1] = 0; avcc[2] = 0; avcc[3] = 64;
    avcc[4] = 0x65;
    memset(avcc + 5, 0xAB, 63);

    tailrtc_video_frame_t vf = {0};
    vf.codec = TAILRTC_CODEC_H264;
    vf.data = avcc;
    vf.len = sizeof(avcc);
    vf.is_avcc = 1;
    vf.rtp_timestamp_90khz = rtp_ts;
    vf.is_keyframe = 1;
    vf.sps = sps;
    vf.sps_len = sizeof(sps);
    vf.pps = pps;
    vf.pps_len = sizeof(pps);
    CHECK(tailrtc_send_video_frame_ex(rtc, &vf) == 2);

    int rtp_rx = 0;
    uint64_t deadline = tailrtc_now_ms() + 2000ULL;
    while (tailrtc_now_ms() < deadline && rtp_rx < 2) {
        if (!test_poll_read(expected_ep->sock, 10)) continue;
        uint8_t rx[2048];
        for (;;) {
            ssize_t n = tailrtc_recvfrom(expected_ep->sock, rx, sizeof(rx), 0, NULL, NULL);
            if (n <= 0) break;
            if (tailrtc_demux_packet(rx, (size_t)n) == TAILRTC_PKT_RTP) {
                int rlen = (int)n;
                CHECK(tailrtc_srtp_unprotect_rtp(srtp, rx, &rlen) == 0);
                CHECK(rlen > 12);
                rtp_rx++;
            }
        }
    }
    CHECK(rtp_rx == 2);
}

/* Scenarios 1, 2, 3: Dual-stack competing nominations during DTLS establishment */
static void run_dualstack_race(int first_v6, int dtls_on_first)
{
    test_session_t ts;
    start_session(&ts, "active");

    peer_ep_t ep1, ep2;
    init_peer_ep(&ep1, first_v6, ts.srv_port);
    init_peer_ep(&ep2, !first_v6, ts.srv_port);

    peer_ep_t *dtls_ep = dtls_on_first ? &ep1 : &ep2;
    CHECK(tailrtc_dtls_start(ts.peer_dtls, 0, ts.srv_fp, peer_dtls_send, dtls_ep) == 0);

    send_use_candidate(&ep1, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x10u);
    wait_ice_connected(ts.rtc);

    tailrtc_srtp_keys_t keys;
    memset(&keys, 0, sizeof(keys));
    if (dtls_on_first) {
        /* Start DTLS on ep1, then have ep2 nominate & pass STUN verification mid-handshake */
        CHECK(tailrtc_dtls_tick(ts.peer_dtls, &keys) >= 0);
    }

    send_use_candidate(&ep2, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x20u);
    CHECK(recv_and_reply_stun_req(&ts, &ep2, 1, NULL, NULL, 2000) == 1);

    complete_dtls_on_ep(&ts, dtls_ep, 0, &keys);
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(&keys);
    CHECK(srtp != NULL);
    assert_video_arrives_on(ts.rtc, srtp, dtls_ep, 90000);

    tailrtc_destroy(ts.rtc);
    tailrtc_srtp_destroy(srtp);
    tailrtc_dtls_destroy(ts.peer_dtls);
    tailrtc_sock_close(ep1.sock);
    tailrtc_sock_close(ep2.sock);
}

/* Scenario 4: Three-peer A/B/C race where B verifies before C nominates, then DTLS arrives on B */
static void run_three_peer_abc_race(void)
{
    test_session_t ts;
    start_session(&ts, "active");

    peer_ep_t epA, epB, epC;
    init_peer_ep(&epA, 0, ts.srv_port);
    init_peer_ep(&epB, 1, ts.srv_port);
    init_peer_ep(&epC, 0, ts.srv_port);

    CHECK(tailrtc_dtls_start(ts.peer_dtls, 0, ts.srv_fp, peer_dtls_send, &epB) == 0);

    send_use_candidate(&epA, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x30u);
    wait_ice_connected(ts.rtc);

    send_use_candidate(&epB, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x40u);
    CHECK(recv_and_reply_stun_req(&ts, &epB, 1, NULL, NULL, 2000) == 1);

    send_use_candidate(&epC, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x50u);
    CHECK(recv_and_reply_stun_req(&ts, &epC, 1, NULL, NULL, 2000) == 1);

    tailrtc_srtp_keys_t keys;
    complete_dtls_on_ep(&ts, &epB, 0, &keys);
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(&keys);
    CHECK(srtp != NULL);
    assert_video_arrives_on(ts.rtc, srtp, &epB, 90000);

    tailrtc_destroy(ts.rtc);
    tailrtc_srtp_destroy(srtp);
    tailrtc_dtls_destroy(ts.peer_dtls);
    tailrtc_sock_close(epA.sock);
    tailrtc_sock_close(epB.sock);
    tailrtc_sock_close(epC.sock);
}

/* Scenario 5: ClientHello arrives on B before STUN verification + repeated nomination on A while B waits */
static void run_clienthello_before_verification(void)
{
    test_session_t ts;
    start_session(&ts, "active");

    peer_ep_t epA, epB;
    init_peer_ep(&epA, 0, ts.srv_port);
    init_peer_ep(&epB, 1, ts.srv_port);

    CHECK(tailrtc_dtls_start(ts.peer_dtls, 0, ts.srv_fp, peer_dtls_send, &epB) == 0);

    send_use_candidate(&epA, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x60u);
    wait_ice_connected(ts.rtc);

    send_use_candidate(&epB, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x70u);
    uint8_t saved_req[256];
    size_t saved_len = 0;
    CHECK(recv_and_reply_stun_req(&ts, &epB, 0, saved_req, &saved_len, 2000) == 1);

    /* Send ClientHello on B while B is still unverified, and repeat USE-CANDIDATE on A */
    tailrtc_srtp_keys_t keys;
    memset(&keys, 0, sizeof(keys));
    CHECK(tailrtc_dtls_tick(ts.peer_dtls, &keys) >= 0);
    send_use_candidate(&epA, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x61u);

    /* Now deliver B's STUN Binding Success Response; DTLS retransmit on B must complete handshake */
    send_stun_reply_for_saved(&ts, &epB, saved_req, saved_len);

    complete_dtls_on_ep(&ts, &epB, 0, &keys);
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(&keys);
    CHECK(srtp != NULL);
    assert_video_arrives_on(ts.rtc, srtp, &epB, 90000);

    tailrtc_destroy(ts.rtc);
    tailrtc_srtp_destroy(srtp);
    tailrtc_dtls_destroy(ts.peer_dtls);
    tailrtc_sock_close(epA.sock);
    tailrtc_sock_close(epB.sock);
}

#if !defined(TAILRTC_DTLS_SERVER_ONLY)
/* Scenario 6: Passive offer (TailRTC acts as DTLS client), server listens only on verified peer B */
static void run_passive_offer_dtls_client_race(void)
{
    test_session_t ts;
    start_session(&ts, "passive");

    peer_ep_t epA, epB;
    init_peer_ep(&epA, 0, ts.srv_port);
    init_peer_ep(&epB, 1, ts.srv_port);

    /* Peer is DTLS server (is_server = 1) listening on epB */
    CHECK(tailrtc_dtls_start(ts.peer_dtls, 1, ts.srv_fp, peer_dtls_send, &epB) == 0);

    send_use_candidate(&epA, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x80u);
    wait_ice_connected(ts.rtc);

    send_use_candidate(&epB, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0x90u);
    CHECK(recv_and_reply_stun_req(&ts, &epB, 1, NULL, NULL, 2000) == 1);

    tailrtc_srtp_keys_t keys;
    complete_dtls_on_ep(&ts, &epB, 1, &keys);
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(&keys);
    CHECK(srtp != NULL);
    assert_video_arrives_on(ts.rtc, srtp, &epB, 90000);

    tailrtc_destroy(ts.rtc);
    tailrtc_srtp_destroy(srtp);
    tailrtc_dtls_destroy(ts.peer_dtls);
    tailrtc_sock_close(epA.sock);
    tailrtc_sock_close(epB.sock);
}
#endif

/* Scenario 7: Delayed pre-DTLS STUN response cannot hijack established session; post-DTLS migration works */
static void run_established_migration_and_delayed_resp(void)
{
    test_session_t ts;
    start_session(&ts, "active");

    peer_ep_t epA, epB;
    init_peer_ep(&epA, 1, ts.srv_port);
    init_peer_ep(&epB, 0, ts.srv_port);

    CHECK(tailrtc_dtls_start(ts.peer_dtls, 0, ts.srv_fp, peer_dtls_send, &epA) == 0);

    send_use_candidate(&epA, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0xA0u);
    wait_ice_connected(ts.rtc);

    /* B nominates before DTLS completes; hold the outbound STUN check */
    send_use_candidate(&epB, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0xB0u);
    uint8_t saved_req[256];
    size_t saved_len = 0;
    CHECK(recv_and_reply_stun_req(&ts, &epB, 0, saved_req, &saved_len, 2000) == 1);

    tailrtc_srtp_keys_t keys;
    complete_dtls_on_ep(&ts, &epA, 0, &keys);
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(&keys);
    CHECK(srtp != NULL);

    /* Deliver delayed pre-DTLS STUN response from B -> must NOT move established session off A */
    send_stun_reply_for_saved(&ts, &epB, saved_req, saved_len);
    test_sleep_ms(30);
    assert_video_arrives_on(ts.rtc, srtp, &epA, 90000);

    /* Now trigger genuine post-DTLS migration to B */
    send_use_candidate(&epB, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0xB1u);
    CHECK(recv_and_reply_stun_req(&ts, &epB, 1, NULL, NULL, 2000) == 1);
    test_sleep_ms(30);
    assert_video_arrives_on(ts.rtc, srtp, &epB, 180000);

    tailrtc_destroy(ts.rtc);
    tailrtc_srtp_destroy(srtp);
    tailrtc_dtls_destroy(ts.peer_dtls);
    tailrtc_sock_close(epA.sock);
    tailrtc_sock_close(epB.sock);
}

/* Scenario 8: Unverified pending peer and rogue peer DTLS packets are dropped */
static void run_unverified_and_rogue_dtls_rejected(void)
{
    test_session_t ts;
    start_session(&ts, "active");

    peer_ep_t epA, epB, epRogue;
    init_peer_ep(&epA, 1, ts.srv_port);
    init_peer_ep(&epB, 0, ts.srv_port);
    init_peer_ep(&epRogue, 0, ts.srv_port);

    CHECK(tailrtc_dtls_start(ts.peer_dtls, 0, ts.srv_fp, peer_dtls_send, &epA) == 0);

    send_use_candidate(&epA, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0xC0u);
    wait_ice_connected(ts.rtc);

    /* B nominates but does NOT verify; both B and Rogue send DTLS fatal alerts */
    send_use_candidate(&epB, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0xC1u);
    const uint8_t bogus_dtls[25] = {
        0x15u, 0xFEu, 0xFDu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u,
        0x00u, 0x02u, 0x02u, 0x28u
    };
    (void)tailrtc_sendto(epB.sock, bogus_dtls, 15u, 0,
                         (const struct sockaddr *)&epB.srv_addr, epB.srv_len);
    (void)tailrtc_sendto(epRogue.sock, bogus_dtls, 15u, 0,
                         (const struct sockaddr *)&epRogue.srv_addr, epRogue.srv_len);

    tailrtc_srtp_keys_t keys;
    complete_dtls_on_ep(&ts, &epA, 0, &keys);
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(&keys);
    CHECK(srtp != NULL);
    assert_video_arrives_on(ts.rtc, srtp, &epA, 90000);

    tailrtc_destroy(ts.rtc);
    tailrtc_srtp_destroy(srtp);
    tailrtc_dtls_destroy(ts.peer_dtls);
    tailrtc_sock_close(epA.sock);
    tailrtc_sock_close(epB.sock);
    tailrtc_sock_close(epRogue.sock);
}

/* Scenario 9: Eight competing pending peers exercise the STUN TX ring without wrapping */
static void run_eight_pending_peers_delayed_resp(void)
{
    test_session_t ts;
    start_session(&ts, "active");

    peer_ep_t epA, epP[8];
    init_peer_ep(&epA, 0, ts.srv_port);
    for (int i = 0; i < 8; i++) {
        init_peer_ep(&epP[i], (i == 0) ? 1 : 0, ts.srv_port);
    }

    CHECK(tailrtc_dtls_start(ts.peer_dtls, 0, ts.srv_fp, peer_dtls_send, &epP[0]) == 0);

    send_use_candidate(&epA, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0xD0u);
    wait_ice_connected(ts.rtc);

    for (int i = 0; i < 8; i++) {
        send_use_candidate(&epP[i], ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, (uint8_t)(0xE0u + i));
    }

    /* Capture B's initial STUN check, then wait for 4 periodic retry batches (8 + 4*9 = 44 > 32) */
    uint8_t saved_req[256];
    size_t saved_len = 0;
    CHECK(recv_and_reply_stun_req(&ts, &epP[0], 0, saved_req, &saved_len, 2000) == 1);
    for (int retry = 0; retry < 4; retry++) {
        CHECK(recv_and_reply_stun_req(&ts, &epP[0], 0, NULL, NULL, 1000) == 1);
    }

    /* Reply to B's original (first) STUN check -> must still match in 128-entry TX ring */
    send_stun_reply_for_saved(&ts, &epP[0], saved_req, saved_len);

    tailrtc_srtp_keys_t keys;
    complete_dtls_on_ep(&ts, &epP[0], 0, &keys);
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(&keys);
    CHECK(srtp != NULL);
    assert_video_arrives_on(ts.rtc, srtp, &epP[0], 90000);

    tailrtc_destroy(ts.rtc);
    tailrtc_srtp_destroy(srtp);
    tailrtc_dtls_destroy(ts.peer_dtls);
    tailrtc_sock_close(epA.sock);
    for (int i = 0; i < 8; i++) {
        tailrtc_sock_close(epP[i].sock);
    }
}

/* Scenario 10: Delayed ClientHello from verified B during A's active handshake cannot hijack A */
static void run_delayed_clienthello_pinned_active(void)
{
    test_session_t ts;
    start_session(&ts, "active");

    peer_ep_t epA, epB;
    init_peer_ep(&epA, 1, ts.srv_port);
    init_peer_ep(&epB, 0, ts.srv_port);

    CHECK(tailrtc_dtls_start(ts.peer_dtls, 0, ts.srv_fp, peer_dtls_send, &epA) == 0);
    tailrtc_dtls_t *b_dtls = tailrtc_dtls_create();
    CHECK(b_dtls != NULL);
    CHECK(tailrtc_dtls_start(b_dtls, 0, ts.srv_fp, peer_dtls_send, &epB) == 0);

    send_use_candidate(&epA, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0xF0u);
    wait_ice_connected(ts.rtc);
    send_use_candidate(&epB, ts.srv_ufrag, ts.srv_pwd, ts.peer_ufrag, 0xF1u);
    CHECK(recv_and_reply_stun_req(&ts, &epB, 1, NULL, NULL, 2000) == 1);

    /* Start DTLS on A and wait until host responds on A (dtls_rx_seen == 1 on host) */
    tailrtc_srtp_keys_t keys, b_keys;
    memset(&keys, 0, sizeof(keys));
    memset(&b_keys, 0, sizeof(b_keys));
    CHECK(tailrtc_dtls_tick(ts.peer_dtls, &keys) >= 0);
    int saw_srv_dtls = 0;
    uint64_t deadline = tailrtc_now_ms() + 2000ULL;
    while (tailrtc_now_ms() < deadline && !saw_srv_dtls) {
        if (!test_poll_read(epA.sock, 10)) continue;
        uint8_t rx[2048];
        for (;;) {
            ssize_t n = tailrtc_recvfrom(epA.sock, rx, sizeof(rx), 0, NULL, NULL);
            if (n <= 0) break;
            if (tailrtc_demux_packet(rx, (size_t)n) == TAILRTC_PKT_DTLS) {
                /* Inject delayed ClientHello from verified B BEFORE feeding A's next flight */
                CHECK(tailrtc_dtls_tick(b_dtls, &b_keys) >= 0);
                test_sleep_ms(20);
                CHECK(tailrtc_dtls_feed_packet(ts.peer_dtls, rx, (size_t)n, &keys) >= 0);
                saw_srv_dtls = 1;
                break;
            }
        }
    }
    CHECK(saw_srv_dtls == 1);

    complete_dtls_on_ep(&ts, &epA, 0, &keys);
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(&keys);
    CHECK(srtp != NULL);
    assert_video_arrives_on(ts.rtc, srtp, &epA, 90000);

    tailrtc_destroy(ts.rtc);
    tailrtc_srtp_destroy(srtp);
    tailrtc_dtls_destroy(b_dtls);
    tailrtc_dtls_destroy(ts.peer_dtls);
    tailrtc_sock_close(epA.sock);
    tailrtc_sock_close(epB.sock);
}

int main(void)
{
#if defined(_WIN32)
    WSADATA wsa;
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
    CHECK(tailrtc_srtp_global_init() == 0);

    run_dualstack_race(1, 1); /* IPv6-first, IPv4-competing, DTLS on IPv6 */
    run_dualstack_race(0, 1); /* IPv4-first, IPv6-competing, DTLS on IPv4 */
    run_dualstack_race(0, 0); /* IPv4-first, IPv6-competing, DTLS on IPv6 */
    run_three_peer_abc_race();
    run_clienthello_before_verification();
#if !defined(TAILRTC_DTLS_SERVER_ONLY)
    run_passive_offer_dtls_client_race();
#endif
    run_established_migration_and_delayed_resp();
    run_unverified_and_rogue_dtls_rejected();
    run_eight_pending_peers_delayed_resp();
    run_delayed_clienthello_pinned_active();

    printf("test_session_dualstack: PASS\n");
    return 0;
}
