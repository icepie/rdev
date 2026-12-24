#include "support.h"

typedef struct peer_udp6_ctx_s {
    tailrtc_sock_t sock;
    struct sockaddr_in6 server_addr;
} peer_udp6_ctx_t;

static int peer_dtls6_send(void *vctx, const uint8_t *buf, size_t len)
{
    peer_udp6_ctx_t *p = (peer_udp6_ctx_t *)vctx;
    ssize_t n = tailrtc_sendto(p->sock, buf, len, 0,
                               (const struct sockaddr *)&p->server_addr,
                               sizeof(p->server_addr));
    return (n < 0) ? -1 : (int)n;
}

static tailrtc_sock_t make_loopback_udp6_sock(uint16_t *out_port)
{
    tailrtc_sock_t s = socket(AF_INET6, SOCK_DGRAM, 0);
    CHECK(tailrtc_sock_is_valid(s));
    test_set_nonblock(s);

    struct sockaddr_in6 addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin6_family = AF_INET6;
    addr.sin6_addr = in6addr_loopback;
    addr.sin6_port = 0;
    CHECK(bind(s, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    socklen_t alen = sizeof(addr);
    CHECK(getsockname(s, (struct sockaddr *)&addr, &alen) == 0);
    *out_port = ntohs(addr.sin6_port);
    return s;
}

void run_ipv6_loopback_session_scenario(void)
{
    session_cb_state_t cb_state;
    memset(&cb_state, 0, sizeof(cb_state));
    atomic_init(&cb_state.connected_count, 0);
    atomic_init(&cb_state.disconnected_count, 0);
    atomic_init(&cb_state.keyframe_req_count, 0);
    atomic_init(&cb_state.destroy_cb_done, 0);
    atomic_init(&cb_state.rtc_handle, NULL);

    tailrtc_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.user_data = &cb_state;
    cfg.on_connected = on_connected_cb;
    cfg.on_disconnected = on_disconnected_cb;
    cfg.max_bitrate_bps = 10000000u;
    cfg.mtu = 1200u;
    cfg.tailscale_only = 0;

    tailrtc_t *rtc = tailrtc_create(&cfg);
    CHECK(rtc != NULL);

    uint16_t server_port = tailrtc_local_port(rtc);
    CHECK(server_port > 0);

    uint16_t peer_port = 0;
    tailrtc_sock_t peer_sock = make_loopback_udp6_sock(&peer_port);

    tailrtc_dtls_t *peer_dtls = tailrtc_dtls_create();
    CHECK(peer_dtls != NULL);

    const char *peer_ufrag = "v6ufrag1";
    const char *peer_pwd = "v6password12345678901234";
    char offer_sdp[2048];
    int olen = snprintf(
        offer_sdp, sizeof(offer_sdp),
        "v=0\r\n"
        "o=- 3001 2 IN IP6 ::1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP6 ::1\r\n"
        "a=candidate:1 1 udp 2122260223 ::1 %u typ host generation 0\r\n"
        "a=ice-ufrag:%s\r\n"
        "a=ice-pwd:%s\r\n"
        "a=fingerprint:sha-256 %s\r\n"
        "a=setup:active\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640032\r\n",
        (unsigned)peer_port, peer_ufrag, peer_pwd, tailrtc_dtls_fingerprint(peer_dtls));
    CHECK(olen > 0 && (size_t)olen < sizeof(offer_sdp));

    const char *host_ips[] = {"::1"};
    char answer_sdp[4096];
    CHECK(tailrtc_handle_offer(rtc, offer_sdp, host_ips, 1, answer_sdp, sizeof(answer_sdp)) == 0);
    CHECK(strstr(answer_sdp, "c=IN IP6 ::1\r\n") != NULL);
    CHECK(strstr(answer_sdp, " ::1 ") != NULL);

    char srv_ufrag[64], srv_pwd[128], srv_fp[128];
    CHECK(parse_answer_field(answer_sdp, "a=ice-ufrag:", srv_ufrag, sizeof(srv_ufrag)) == 0);
    CHECK(parse_answer_field(answer_sdp, "a=ice-pwd:", srv_pwd, sizeof(srv_pwd)) == 0);
    CHECK(parse_answer_field(answer_sdp, "a=fingerprint:sha-256 ", srv_fp, sizeof(srv_fp)) == 0);

    peer_udp6_ctx_t pctx;
    memset(&pctx, 0, sizeof(pctx));
    pctx.sock = peer_sock;
    pctx.server_addr.sin6_family = AF_INET6;
    pctx.server_addr.sin6_addr = in6addr_loopback;
    pctx.server_addr.sin6_port = htons(server_port);

    CHECK(tailrtc_dtls_start(peer_dtls, 0, srv_fp, peer_dtls6_send, &pctx) == 0);

    const uint8_t tx_id[12] = {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC};
    uint8_t stun_req[256];
    int slen = tailrtc_stun_build_binding_request(
        srv_ufrag, peer_ufrag, srv_pwd, 0x33445566778899AAULL, tx_id, stun_req, sizeof(stun_req));
    CHECK(slen > 20);
    CHECK(tailrtc_sendto(peer_sock, stun_req, (size_t)slen, 0,
                 (const struct sockaddr *)&pctx.server_addr, sizeof(pctx.server_addr)) == slen);

    tailrtc_srtp_keys_t peer_keys;
    memset(&peer_keys, 0, sizeof(peer_keys));
    int saw_ipv6_stun_resp = 0;
    int peer_dtls_done = 0;
    int dtls_kicked = 0;
    uint64_t deadline = tailrtc_now_ms() + 5000ULL;

    while (tailrtc_now_ms() < deadline &&
           !(saw_ipv6_stun_resp && peer_dtls_done && atomic_load(&cb_state.connected_count) == 1)) {
        tailrtc_stats_t st;
        tailrtc_get_stats(rtc, &st);
        if (st.ice_connected && !dtls_kicked) {
            CHECK(tailrtc_dtls_tick(peer_dtls, &peer_keys) >= 0);
            dtls_kicked = 1;
        }
        if (test_poll_read(peer_sock, 10)) {
            uint8_t rx[2048];
            for (;;) {
                ssize_t n = tailrtc_recvfrom(peer_sock, rx, sizeof(rx), 0, NULL, NULL);
                if (n <= 0) break;
                tailrtc_pkt_kind_t k = tailrtc_demux_packet(rx, (size_t)n);
                if (k == TAILRTC_PKT_STUN && n >= 44 && rx[0] == 0x01u && rx[1] == 0x01u &&
                    memcmp(rx + 8, tx_id, 12) == 0) {
                    /* Verify IPv6 XOR-MAPPED-ADDRESS (family 0x02) for [::1]:peer_port */
                    CHECK(rx[20] == 0x00u && rx[21] == 0x20u);
                    CHECK(rx[22] == 0x00u && rx[23] == 20u);
                    CHECK(rx[24] == 0x00u && rx[25] == 0x02u);
                    uint16_t xport = (uint16_t)(((uint16_t)rx[26] << 8) | rx[27]);
                    CHECK((uint16_t)(xport ^ 0x2112u) == peer_port);
                    uint8_t mask[16] = {0x21u, 0x12u, 0xA4u, 0x42u};
                    memcpy(mask + 4u, tx_id, 12u);
                    uint8_t dec[16];
                    for (size_t i = 0; i < 16u; i++) {
                        dec[i] = (uint8_t)(rx[28u + i] ^ mask[i]);
                    }
                    CHECK(memcmp(dec, in6addr_loopback.s6_addr, 16u) == 0);
                    saw_ipv6_stun_resp = 1;
                } else if (k == TAILRTC_PKT_DTLS && !peer_dtls_done) {
                    int r = tailrtc_dtls_feed_packet(peer_dtls, rx, (size_t)n, &peer_keys);
                    CHECK(r >= 0);
                    if (r == 1) peer_dtls_done = 1;
                }
            }
        }
        if (dtls_kicked && !peer_dtls_done) {
            int r = tailrtc_dtls_tick(peer_dtls, &peer_keys);
            CHECK(r >= 0);
            if (r == 1) peer_dtls_done = 1;
        }
    }

    CHECK(saw_ipv6_stun_resp == 1);
    CHECK(peer_dtls_done == 1);
    CHECK(atomic_load(&cb_state.connected_count) == 1);

    /* Send an H.264 IDR frame over IPv6 and verify peer receives & SRTP-unprotects it */
    tailrtc_srtp_t *peer_srtp = tailrtc_srtp_create(&peer_keys);
    CHECK(peer_srtp != NULL);

    uint8_t sps[8] = {0x67, 0x64, 0x00, 0x32, 0xAC, 0xD9, 0x40, 0x50};
    uint8_t pps[4] = {0x68, 0xEB, 0xEC, 0xB2};
    uint8_t avcc[4 + 64];
    avcc[0] = 0; avcc[1] = 0; avcc[2] = 0; avcc[3] = 64;
    avcc[4] = 0x65;
    memset(avcc + 5, 0xCD, 63);
    tailrtc_video_frame_t vf = {0};
    vf.codec = TAILRTC_CODEC_H264;
    vf.data = avcc;
    vf.len = sizeof(avcc);
    vf.is_avcc = 1;
    vf.rtp_timestamp_90khz = 90000;
    vf.is_keyframe = 1;
    vf.sps = sps;
    vf.sps_len = sizeof(sps);
    vf.pps = pps;
    vf.pps_len = sizeof(pps);
    CHECK(tailrtc_send_video_frame_ex(rtc, &vf) == 2);

    int rtp_received = 0;
    deadline = tailrtc_now_ms() + 2000ULL;
    while (tailrtc_now_ms() < deadline && rtp_received < 2) {
        if (test_poll_read(peer_sock, 10)) {
            uint8_t rx[2048];
            for (;;) {
                ssize_t n = tailrtc_recvfrom(peer_sock, rx, sizeof(rx), 0, NULL, NULL);
                if (n <= 0) break;
                if (tailrtc_demux_packet(rx, (size_t)n) == TAILRTC_PKT_RTP) {
                    int rlen = (int)n;
                    CHECK(tailrtc_srtp_unprotect_rtp(peer_srtp, rx, &rlen) == 0);
                    CHECK(rlen > 12);
                    rtp_received++;
                }
            }
        }
    }
    CHECK(rtp_received == 2);

    tailrtc_destroy(rtc);
    tailrtc_srtp_destroy(peer_srtp);
    tailrtc_dtls_destroy(peer_dtls);
    tailrtc_sock_close(peer_sock);
}

void run_tailscale_only_rejection_scenario(void)
{
    session_cb_state_t cb_state;
    memset(&cb_state, 0, sizeof(cb_state));
    atomic_init(&cb_state.connected_count, 0);
    atomic_init(&cb_state.disconnected_count, 0);

    tailrtc_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.user_data = &cb_state;
    cfg.on_connected = on_connected_cb;
    cfg.on_disconnected = on_disconnected_cb;
    cfg.tailscale_only = 1;

    tailrtc_t *rtc = tailrtc_create(&cfg);
    CHECK(rtc != NULL);

    uint16_t server_port = tailrtc_local_port(rtc);
    CHECK(server_port > 0);

    uint16_t peer4_port = 0;
    tailrtc_sock_t peer4_sock = make_loopback_udp_sock(&peer4_port);
    uint16_t peer6_port = 0;
    tailrtc_sock_t peer6_sock = make_loopback_udp6_sock(&peer6_port);

    tailrtc_dtls_t *peer_dtls = tailrtc_dtls_create();
    CHECK(peer_dtls != NULL);

    const char *peer_ufrag = "lanufrag";
    const char *peer_pwd = "lanpassword1234567890123";
    char offer_sdp[2048];
    int olen = snprintf(
        offer_sdp, sizeof(offer_sdp),
        "v=0\r\n"
        "o=- 4001 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 127.0.0.1\r\n"
        "a=candidate:1 1 udp 2122260223 127.0.0.1 %u typ host generation 0\r\n"
        "a=candidate:2 1 udp 2122259967 ::1 %u typ host generation 0\r\n"
        "a=candidate:3 1 udp 2122259711 192.168.1.50 55555 typ host generation 0\r\n"
        "a=candidate:4 1 udp 2122259455 fd00::1 55556 typ host generation 0\r\n"
        "a=ice-ufrag:%s\r\n"
        "a=ice-pwd:%s\r\n"
        "a=fingerprint:sha-256 %s\r\n"
        "a=setup:active\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640032\r\n",
        (unsigned)peer4_port, (unsigned)peer6_port, peer_ufrag, peer_pwd, tailrtc_dtls_fingerprint(peer_dtls));
    CHECK(olen > 0 && (size_t)olen < sizeof(offer_sdp));

    const char *host_ips[] = {"100.64.0.1", "fd7a:115c:a1e0::1"};
    char answer_sdp[4096];
    CHECK(tailrtc_handle_offer(rtc, offer_sdp, host_ips, 2, answer_sdp, sizeof(answer_sdp)) == 0);

    char srv_ufrag[64], srv_pwd[128];
    CHECK(parse_answer_field(answer_sdp, "a=ice-ufrag:", srv_ufrag, sizeof(srv_ufrag)) == 0);
    CHECK(parse_answer_field(answer_sdp, "a=ice-pwd:", srv_pwd, sizeof(srv_pwd)) == 0);

    /* Wait 120 ms (> 2x 50 ms STUN check interval) and verify no outbound STUN check hits 127.0.0.1 or ::1 */
    test_usleep(120000);
    uint8_t rx[2048];
    CHECK(tailrtc_recvfrom(peer4_sock, rx, sizeof(rx), 0, NULL, NULL) < 0);
    CHECK(tailrtc_recvfrom(peer6_sock, rx, sizeof(rx), 0, NULL, NULL) < 0);

    /* Send valid authenticated STUN Binding Requests from 127.0.0.1 and ::1 -> MUST be dropped */
    const uint8_t tx4[12] = {1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23};
    const uint8_t tx6[12] = {2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24};
    uint8_t req4[256], req6[256];
    int len4 = tailrtc_stun_build_binding_request(srv_ufrag, peer_ufrag, srv_pwd, 1ULL, tx4, req4, sizeof(req4));
    int len6 = tailrtc_stun_build_binding_request(srv_ufrag, peer_ufrag, srv_pwd, 2ULL, tx6, req6, sizeof(req6));
    CHECK(len4 > 20 && len6 > 20);

    struct sockaddr_in srv4;
    memset(&srv4, 0, sizeof(srv4));
    srv4.sin_family = AF_INET;
    srv4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    srv4.sin_port = htons(server_port);
    CHECK(tailrtc_sendto(peer4_sock, req4, (size_t)len4, 0, (const struct sockaddr *)&srv4, sizeof(srv4)) == len4);

    struct sockaddr_in6 srv6;
    memset(&srv6, 0, sizeof(srv6));
    srv6.sin6_family = AF_INET6;
    srv6.sin6_addr = in6addr_loopback;
    srv6.sin6_port = htons(server_port);
    CHECK(tailrtc_sendto(peer6_sock, req6, (size_t)len6, 0, (const struct sockaddr *)&srv6, sizeof(srv6)) == len6);

    test_usleep(120000);
    CHECK(tailrtc_recvfrom(peer4_sock, rx, sizeof(rx), 0, NULL, NULL) < 0);
    CHECK(tailrtc_recvfrom(peer6_sock, rx, sizeof(rx), 0, NULL, NULL) < 0);

    tailrtc_stats_t st;
    tailrtc_get_stats(rtc, &st);
    CHECK(st.ice_connected == 0);
    CHECK(st.dtls_connected == 0);
    CHECK(st.connected == 0);
    CHECK(atomic_load(&cb_state.connected_count) == 0);

    tailrtc_destroy(rtc);
    tailrtc_dtls_destroy(peer_dtls);
    tailrtc_sock_close(peer4_sock);
    tailrtc_sock_close(peer6_sock);
}

void run_h265_main10_negotiation_scenario(void)
{
    const char *host_ips[] = {"127.0.0.1"};
    char answer_sdp[4096];
    tailrtc_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));

    const char *dual_offer =
        "v=0\r\n"
        "o=- 6001 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 114 115 116 117 104\r\n"
        "c=IN IP4 127.0.0.1\r\n"
        "a=ice-ufrag:m10ufrag\r\n"
        "a=ice-pwd:m10password1234567890123\r\n"
        "a=fingerprint:sha-256 11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00\r\n"
        "a=setup:active\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:114 H265/90000\r\n"
        "a=fmtp:114 level-id=120;profile-id=1;tier-flag=0;tx-mode=SRST\r\n"
        "a=rtpmap:115 rtx/90000\r\n"
        "a=fmtp:115 apt=114\r\n"
        "a=rtpmap:116 H265/90000\r\n"
        "a=fmtp:116 level-id=120;profile-id=2;tier-flag=0;tx-mode=SRST\r\n"
        "a=rtpmap:117 rtx/90000\r\n"
        "a=fmtp:117 apt=116\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n";

    tailrtc_t *rtc_dual = tailrtc_create(&cfg);
    CHECK(rtc_dual != NULL);
    tailrtc_set_preferred_codec(rtc_dual, "H265");
    tailrtc_set_prefer_h265_main10(rtc_dual, 1);
    CHECK(tailrtc_handle_offer(rtc_dual, dual_offer, host_ips, 1, answer_sdp, sizeof(answer_sdp)) == 0);
    tailrtc_stats_t st;
    tailrtc_get_stats(rtc_dual, &st);
    CHECK(st.negotiated_h265_profile_id == 2);
    CHECK(strstr(answer_sdp, "profile-id=2") != NULL);
    tailrtc_destroy(rtc_dual);

    const char *main_only_offer =
        "v=0\r\n"
        "o=- 6002 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 114 104\r\n"
        "c=IN IP4 127.0.0.1\r\n"
        "a=ice-ufrag:m08ufrag\r\n"
        "a=ice-pwd:m08password1234567890123\r\n"
        "a=fingerprint:sha-256 11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00\r\n"
        "a=setup:active\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:114 H265/90000\r\n"
        "a=fmtp:114 level-id=120;profile-id=1;tier-flag=0;tx-mode=SRST\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n";

    tailrtc_t *rtc_main = tailrtc_create(&cfg);
    CHECK(rtc_main != NULL);
    tailrtc_set_preferred_codec(rtc_main, "H265");
    tailrtc_set_prefer_h265_main10(rtc_main, 1);
    CHECK(tailrtc_handle_offer(rtc_main, main_only_offer, host_ips, 1, answer_sdp, sizeof(answer_sdp)) == 0);
    tailrtc_get_stats(rtc_main, &st);
    CHECK(st.negotiated_h265_profile_id == 1);
    CHECK(strstr(answer_sdp, "profile-id=1") != NULL);
    tailrtc_destroy(rtc_main);
}
