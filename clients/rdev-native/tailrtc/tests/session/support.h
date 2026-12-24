#ifndef TAILRTC_TEST_SESSION_SUPPORT_H
#define TAILRTC_TEST_SESSION_SUPPORT_H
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

static inline void test_usleep(unsigned usec)
{
#if defined(_WIN32)
    DWORD ms = (usec + 999u) / 1000u;
    if (ms == 0) ms = 1;
    Sleep(ms);
#else
    usleep(usec);
#endif
}

static inline void test_set_nonblock(tailrtc_sock_t s)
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

static inline int test_poll_read(tailrtc_sock_t s, int timeout_ms)
{
#if defined(_WIN32)
    WSAPOLLFD pfd = {.fd = s, .events = POLLRDNORM, .revents = 0};
    return (WSAPoll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLRDNORM) != 0);
#else
    struct pollfd pfd = {.fd = s, .events = POLLIN, .revents = 0};
    return (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN) != 0);
#endif
}

typedef struct peer_udp_ctx_s {
    tailrtc_sock_t sock;
    struct sockaddr_in server_addr;
} peer_udp_ctx_t;

static inline int peer_dtls_send(void *vctx, const uint8_t *buf, size_t len)
{
    peer_udp_ctx_t *p = (peer_udp_ctx_t *)vctx;
    ssize_t n = tailrtc_sendto(p->sock, buf, len, 0,
                               (const struct sockaddr *)&p->server_addr,
                               sizeof(p->server_addr));
    return (n < 0) ? -1 : (int)n;
}

static inline int parse_answer_field(const char *sdp, const char *prefix, char *out, size_t cap)
{
    const char *p = strstr(sdp, prefix);
    if (!p) {
        return -1;
    }
    p += strlen(prefix);
    size_t i = 0;
    while (p[i] && p[i] != '\r' && p[i] != '\n' && i + 1 < cap) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
    return i > 0 ? 0 : -1;
}

static inline uint32_t parse_answer_ssrc(const char *sdp)
{
    const char *p = strstr(sdp, "a=ssrc:");
    CHECK(p != NULL);
    return (uint32_t)strtoul(p + 7, NULL, 10);
}

typedef struct session_cb_state_s {
    _Atomic int connected_count;
    _Atomic int disconnected_count;
    _Atomic int keyframe_req_count;
    _Atomic int destroy_cb_done;
    int destroy_on_disconnect;
    _Atomic(tailrtc_t *) rtc_handle;

    _Atomic int dc_open_count;
    char dc_label[64];
    _Atomic int dc_msg_count;
    char dc_last_msg[256];
    size_t dc_last_msg_len;
} session_cb_state_t;

static inline void on_connected_cb(void *ud)
{
    session_cb_state_t *st = (session_cb_state_t *)ud;
    atomic_fetch_add(&st->connected_count, 1);
}

static inline void on_disconnected_cb(void *ud)
{
    session_cb_state_t *st = (session_cb_state_t *)ud;
    atomic_fetch_add(&st->disconnected_count, 1);
    if (st->destroy_on_disconnect) {
        tailrtc_t *rtc = atomic_exchange(&st->rtc_handle, NULL);
        if (rtc) {
            tailrtc_destroy(rtc);
        }
        atomic_store(&st->destroy_cb_done, 1);
    }
}

static inline void on_keyframe_cb(void *ud)
{
    session_cb_state_t *st = (session_cb_state_t *)ud;
    atomic_fetch_add(&st->keyframe_req_count, 1);
}

static inline void on_dc_open_session_cb(void *ud, const char *label)
{
    session_cb_state_t *st = (session_cb_state_t *)ud;
    if (label) {
        size_t n = strlen(label);
        if (n >= sizeof(st->dc_label)) n = sizeof(st->dc_label) - 1u;
        memcpy(st->dc_label, label, n);
        st->dc_label[n] = '\0';
    }
    atomic_fetch_add(&st->dc_open_count, 1);
}

static inline void on_dc_msg_session_cb(void *ud, const uint8_t *data, size_t len)
{
    session_cb_state_t *st = (session_cb_state_t *)ud;
    size_t n = len < (sizeof(st->dc_last_msg) - 1u) ? len : (sizeof(st->dc_last_msg) - 1u);
    if (data && n > 0) {
        memcpy(st->dc_last_msg, data, n);
    }
    st->dc_last_msg[n] = '\0';
    st->dc_last_msg_len = len;
    atomic_fetch_add(&st->dc_msg_count, 1);
}

static inline tailrtc_sock_t make_loopback_udp_sock(uint16_t *out_port)
{
    tailrtc_sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(tailrtc_sock_is_valid(s));
    test_set_nonblock(s);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(bind(s, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    socklen_t alen = sizeof(addr);
    CHECK(getsockname(s, (struct sockaddr *)&addr, &alen) == 0);
    *out_port = ntohs(addr.sin_port);
    return s;
}

static inline void establish_peer_ice_dtls(tailrtc_t *rtc,
                                    session_cb_state_t *cb_state,
                                    tailrtc_dtls_t *peer_dtls,
                                    peer_udp_ctx_t *pctx,
                                    tailrtc_sock_t peer_sock,
                                    uint16_t server_port,
                                    const char *srv_ufrag,
                                    const char *srv_pwd,
                                    const char *srv_fp,
                                    const char *peer_ufrag,
                                    uint64_t tiebreaker,
                                    const uint8_t tx_id[12],
                                    tailrtc_srtp_keys_t *out_peer_keys)
{
    memset(pctx, 0, sizeof(*pctx));
    pctx->sock = peer_sock;
    pctx->server_addr.sin_family = AF_INET;
    pctx->server_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    pctx->server_addr.sin_port = htons(server_port);

    CHECK(tailrtc_dtls_start(peer_dtls, 0, srv_fp, peer_dtls_send, pctx) == 0);

    uint8_t stun_req[256];
    int slen = tailrtc_stun_build_binding_request(
        srv_ufrag, peer_ufrag, srv_pwd, tiebreaker, tx_id, stun_req, sizeof(stun_req));
    CHECK(slen > 20);
    CHECK(tailrtc_sendto(peer_sock, stun_req, (size_t)slen, 0,
                 (const struct sockaddr *)&pctx->server_addr, sizeof(pctx->server_addr)) == slen);

    memset(out_peer_keys, 0, sizeof(*out_peer_keys));
    int peer_dtls_done = 0;
    int dtls_kicked = 0;
    uint64_t deadline = tailrtc_now_ms() + 5000ULL;

    while (tailrtc_now_ms() < deadline &&
           !(peer_dtls_done && atomic_load(&cb_state->connected_count) == 1)) {
        tailrtc_stats_t st;
        tailrtc_get_stats(rtc, &st);
        if (st.ice_connected && !dtls_kicked) {
            CHECK(tailrtc_dtls_tick(peer_dtls, out_peer_keys) >= 0);
            dtls_kicked = 1;
        }
        if (test_poll_read(peer_sock, 10)) {
            uint8_t rx[2048];
            for (;;) {
                ssize_t n = tailrtc_recvfrom(peer_sock, rx, sizeof(rx), 0, NULL, NULL);
                if (n <= 0) break;
                if (tailrtc_demux_packet(rx, (size_t)n) == TAILRTC_PKT_DTLS && !peer_dtls_done) {
                    int r = tailrtc_dtls_feed_packet(peer_dtls, rx, (size_t)n, out_peer_keys);
                    CHECK(r >= 0);
                    if (r == 1) peer_dtls_done = 1;
                }
            }
        }
        if (dtls_kicked && !peer_dtls_done) {
            int r = tailrtc_dtls_tick(peer_dtls, out_peer_keys);
            CHECK(r >= 0);
            if (r == 1) peer_dtls_done = 1;
        }
    }

    CHECK(peer_dtls_done == 1);
    CHECK(atomic_load(&cb_state->connected_count) == 1);
}


void run_m3_audio_renegotiation_and_dc_scenario(void);
void run_ipv6_loopback_session_scenario(void);
void run_tailscale_only_rejection_scenario(void);
void run_h265_main10_negotiation_scenario(void);
#endif
