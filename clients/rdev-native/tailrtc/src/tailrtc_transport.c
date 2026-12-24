#include "tailrtc_internal.h"

#include <errno.h>
#include <string.h>
#if !defined(_WIN32)
#include <poll.h>
#include <sys/select.h>
#endif

#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

static int is_tailscale_ipv4_be(uint32_t addr_be)
{
    uint32_t ip_host = ntohl(addr_be);
    /* Tailscale CGNAT range: 100.64.0.0/10 */
    return (ip_host & 0xFFC00000u) == 0x64400000u;
}

int tailrtc_is_tailscale_sockaddr(const struct sockaddr_storage *ss)
{
    if (!ss) {
        return 0;
    }
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)ss;
        return is_tailscale_ipv4_be(sin->sin_addr.s_addr);
    }
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)ss;
        const uint8_t *b = sin6->sin6_addr.s6_addr;
        /* IPv4-mapped IPv6 ::ffff:100.64.0.0/106 */
        if (IN6_IS_ADDR_V4MAPPED(&sin6->sin6_addr)) {
            uint32_t addr_be = 0;
            memcpy(&addr_be, b + 12, 4);
            return is_tailscale_ipv4_be(addr_be);
        }
        /* Tailscale IPv6 ULA range: fd7a:115c:a1e0::/48 */
        return (b[0] == 0xfdu && b[1] == 0x7au &&
                b[2] == 0x11u && b[3] == 0x5cu &&
                b[4] == 0xa1u && b[5] == 0xe0u);
    }
    return 0;
}

int tailrtc_normalize_peer_addr(const tailrtc_t *rtc,
                                const struct sockaddr_storage *in,
                                struct sockaddr_storage *out,
                                socklen_t *out_len)
{
    if (!rtc || !in || !out || !out_len) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (rtc->is_dual_stack) {
        if (in->ss_family == AF_INET) {
            const struct sockaddr_in *sa4 = (const struct sockaddr_in *)in;
            struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)out;
            sa6->sin6_family = AF_INET6;
            sa6->sin6_port = sa4->sin_port;
            sa6->sin6_addr.s6_addr[10] = 0xFFu;
            sa6->sin6_addr.s6_addr[11] = 0xFFu;
            memcpy(sa6->sin6_addr.s6_addr + 12, &sa4->sin_addr.s_addr, 4);
            *out_len = (socklen_t)sizeof(struct sockaddr_in6);
            return 0;
        }
        if (in->ss_family == AF_INET6) {
            memcpy(out, in, sizeof(struct sockaddr_in6));
            *out_len = (socklen_t)sizeof(struct sockaddr_in6);
            return 0;
        }
        return -1;
    } else {
        if (in->ss_family == AF_INET) {
            memcpy(out, in, sizeof(struct sockaddr_in));
            *out_len = (socklen_t)sizeof(struct sockaddr_in);
            return 0;
        }
        if (in->ss_family == AF_INET6) {
            const struct sockaddr_in6 *sa6 = (const struct sockaddr_in6 *)in;
            if (IN6_IS_ADDR_V4MAPPED(&sa6->sin6_addr)) {
                struct sockaddr_in *sa4 = (struct sockaddr_in *)out;
                sa4->sin_family = AF_INET;
                sa4->sin_port = sa6->sin6_port;
                memcpy(&sa4->sin_addr.s_addr, sa6->sin6_addr.s6_addr + 12, 4);
                *out_len = (socklen_t)sizeof(struct sockaddr_in);
                return 0;
            }
        }
        return -1;
    }
}

static int sockaddr_eq_storage(const struct sockaddr_storage *a, const struct sockaddr_storage *b)
{
    return tailrtc_sockaddr_eq((const struct sockaddr *)a, (const struct sockaddr *)b);
}

static int set_active_peer(tailrtc_t *rtc, const struct sockaddr_storage *peer, socklen_t peer_len)
{
    if (!rtc || !peer || peer_len == 0) {
        return -1;
    }
    if (atomic_load_explicit(&rtc->tailscale_only, memory_order_acquire) &&
        !tailrtc_is_tailscale_sockaddr(peer)) {
        return -1;
    }
    int peer_changed = (!rtc->has_remote_addr || !sockaddr_eq_storage(&rtc->remote_addr, peer));
    rtc->remote_addr = *peer;
    rtc->remote_addr_len = peer_len;
    rtc->has_remote_addr = 1;
    if (peer_changed && !atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire)) {
        tailrtc_mutex_lock(&rtc->stats_lock);
        rtc->rtt_ms = 0.0;
        tailrtc_mutex_unlock(&rtc->stats_lock);
        rtc->io_rtt_ms = 0.0;
    }
    return 0;
}

static int find_pending_peer(const tailrtc_t *rtc, const struct sockaddr_storage *peer)
{
    for (size_t i = 0; i < rtc->pending_peer_count; i++) {
        if (sockaddr_eq_storage(&rtc->pending_peers[i].addr, peer)) return (int)i;
    }
    return -1;
}

static void remove_pending_peer(tailrtc_t *rtc, size_t idx)
{
    if (idx >= rtc->pending_peer_count) return;
    size_t tail = rtc->pending_peer_count - idx - 1u;
    if (tail > 0) memmove(&rtc->pending_peers[idx], &rtc->pending_peers[idx + 1u], tail * sizeof(rtc->pending_peers[0]));
    rtc->pending_peer_count--;
}

static int add_pending_peer(tailrtc_t *rtc, const struct sockaddr_storage *peer, socklen_t peer_len)
{
    if (!rtc || !peer || peer_len == 0) return -1;
    if (atomic_load_explicit(&rtc->tailscale_only, memory_order_acquire) && !tailrtc_is_tailscale_sockaddr(peer)) return -1;
    int idx = find_pending_peer(rtc, peer);
    if (idx >= 0) { rtc->pending_peers[idx].len = peer_len; return idx; }
    if (rtc->pending_peer_count >= TAILRTC_MAX_PENDING_PEERS) {
        size_t evict = 0;
        for (size_t i = 0; i < rtc->pending_peer_count; i++) {
            if (!rtc->pending_peers[i].verified) { evict = i; break; }
        }
        remove_pending_peer(rtc, evict);
    }
    size_t slot = rtc->pending_peer_count++;
    rtc->pending_peers[slot] = (tailrtc_pending_peer_t){*peer, peer_len, 0};
    return (int)slot;
}

static int has_unverified_pending_peer(const tailrtc_t *rtc)
{
    for (size_t i = 0; i < rtc->pending_peer_count; i++) {
        if (!rtc->pending_peers[i].verified) return 1;
    }
    return 0;
}

void tailrtc_wake_io_thread(tailrtc_t *rtc)
{
#if defined(_WIN32)
    if (tailrtc_sock_is_valid(rtc->wake_sock)) {
        char b = 1;
        (void)send(rtc->wake_sock, &b, 1, 0);
    }
#else
    if (rtc->wake_pipe[1] >= 0) {
        uint8_t b = 1;
        ssize_t ignored = write(rtc->wake_pipe[1], &b, 1);
        (void)ignored;
    }
#endif
}

int tailrtc_dtls_udp_send_cb(void *ctx, const uint8_t *buf, size_t len)
{
    tailrtc_t *rtc = (tailrtc_t *)ctx;
    if (!rtc || !rtc->has_remote_addr || !tailrtc_sock_is_valid(rtc->sock)) {
        return -1;
    }
    ssize_t n = tailrtc_sendto(rtc->sock, buf, len, 0,
                               (const struct sockaddr *)&rtc->remote_addr,
                               rtc->remote_addr_len);
    if (!rtc->local_is_dtls_server && !rtc->dtls_rx_seen &&
        !atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire)) {
        for (size_t i = 0; i < rtc->pending_peer_count; i++) {
            if (rtc->pending_peers[i].verified) {
                (void)tailrtc_sendto(rtc->sock, buf, len, 0,
                    (const struct sockaddr *)&rtc->pending_peers[i].addr, rtc->pending_peers[i].len);
            }
        }
    }
    return (n < 0) ? -1 : (int)n;
}

int tailrtc_sctp_dtls_send_cb(void *ctx, const uint8_t *buf, size_t len)
{
    tailrtc_t *rtc = (tailrtc_t *)ctx;
    if (!rtc || !rtc->dtls || !atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire)) {
        return -1;
    }
    return tailrtc_dtls_write_app_data(rtc->dtls, buf, len);
}

void tailrtc_sctp_dc_open_cb(void *ctx, uint16_t stream_id, const char *label)
{
    (void)stream_id;
    tailrtc_t *rtc = (tailrtc_t *)ctx;
    if (!rtc || !rtc->config.on_datachannel_open ||
        atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
        return;
    }
    rtc->config.on_datachannel_open(rtc->config.user_data, label ? label : "");
}

void tailrtc_sctp_dc_msg_cb(void *ctx, uint16_t stream_id, uint32_t ppid,
                            const uint8_t *data, size_t len)
{
    (void)stream_id;
    (void)ppid;
    tailrtc_t *rtc = (tailrtc_t *)ctx;
    if (!rtc || !rtc->config.on_datachannel_message ||
        atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
        return;
    }
    rtc->config.on_datachannel_message(rtc->config.user_data, data, len);
}

static void fire_cb_void(tailrtc_t *rtc, void (*cb)(void *))
{
    if (!cb || atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
        return;
    }
    cb(rtc->config.user_data);
}

/* Called from io_thread_main. */
void tailrtc_fire_target_bitrate(tailrtc_t *rtc, uint32_t bitrate_bps)
{
    if (!rtc->config.on_target_bitrate ||
        atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
        return;
    }
    rtc->config.on_target_bitrate(rtc->config.user_data, bitrate_bps);
}

int tailrtc_fire_request_keyframe(tailrtc_t *rtc)
{
    if (!rtc->config.on_request_keyframe ||
        atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
        return -1;
    }
    uint64_t now = tailrtc_now_ms();
    uint64_t prev = atomic_load_explicit(&rtc->last_kf_req_ms, memory_order_relaxed);
    while (prev == 0 || (now >= prev && (now - prev) >= 300ULL)) {
        uint64_t next = now == 0 ? 1ULL : now;
        if (atomic_compare_exchange_weak_explicit(
                &rtc->last_kf_req_ms, &prev, next,
                memory_order_acq_rel, memory_order_relaxed)) {
            fire_cb_void(rtc, rtc->config.on_request_keyframe);
            return 1;
        }
    }
    return 0;
}

static void notify_disconnected_once(tailrtc_t *rtc)
{
    atomic_store_explicit(&rtc->connected, 0, memory_order_release);
    atomic_store_explicit(&rtc->dtls_connected, 0, memory_order_release);
    atomic_store_explicit(&rtc->dtls_failed, 1, memory_order_release);
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(
            &rtc->disconnected_notified, &expected, 1,
            memory_order_acq_rel, memory_order_relaxed)) {
        fire_cb_void(rtc, rtc->config.on_disconnected);
    }
}

static void drain_dtls_rx(tailrtc_t *rtc)
{
    uint8_t sctp_buf[1600];
    for (;;) {
        int slen = tailrtc_dtls_read_app_data(rtc->dtls, sctp_buf, sizeof(sctp_buf));
        if (slen > 0) {
            if (rtc->sctp) {
                (void)tailrtc_sctp_feed_packet(rtc->sctp, sctp_buf, (size_t)slen, tailrtc_now_ms());
            }
            continue;
        }
        if (slen < 0) {
            notify_disconnected_once(rtc);
        }
        break;
    }
}

static void maybe_apply_initial_rtt_bwe(tailrtc_t *rtc, double rtt_ms)
{
    uint32_t new_bps = 0;
    if (tailrtc_bwe_on_initial_rtt(&rtc->bwe, rtt_ms, &new_bps) > 0) {
        tailrtc_mutex_lock(&rtc->stats_lock);
        rtc->available_outgoing_bitrate_bps = rtc->bwe.target_bps;
        rtc->target_bitrate_bps = rtc->bwe.target_bps;
        tailrtc_mutex_unlock(&rtc->stats_lock);
        tailrtc_fire_target_bitrate(rtc, new_bps);
    }
}

static void on_dtls_completed(tailrtc_t *rtc, tailrtc_srtp_keys_t *keys)
{
    tailrtc_srtp_t *srtp = tailrtc_srtp_create(keys);
    tailrtc_zeroize(keys, sizeof(*keys));
    if (!srtp) {
        notify_disconnected_once(rtc);
        return;
    }

    if (rtc->last_consent_ms == 0) {
        rtc->last_consent_ms = tailrtc_now_ms();
    }
    rtc->pending_peer_count = 0;
    atomic_store_explicit(&rtc->srtp, srtp, memory_order_release);
    atomic_store_explicit(&rtc->dtls_connected, 1, memory_order_release);
    atomic_store_explicit(&rtc->connected, 1, memory_order_release);

    if (rtc->sctp) {
        tailrtc_sctp_start(rtc->sctp, tailrtc_now_ms());
    }

    tailrtc_mutex_lock(&rtc->stats_lock);
    double init_rtt = rtc->rtt_ms;
    tailrtc_mutex_unlock(&rtc->stats_lock);
    maybe_apply_initial_rtt_bwe(rtc, init_rtt);

    fire_cb_void(rtc, rtc->config.on_connected);
}

static void send_stun_check_to(tailrtc_t *rtc, const struct sockaddr_storage *dest, socklen_t dest_len)
{
    if (atomic_load_explicit(&rtc->tailscale_only, memory_order_acquire) &&
        !tailrtc_is_tailscale_sockaddr(dest)) {
        return;
    }
    uint8_t req[640];
    uint8_t tx_id[12];
    if (tailrtc_random_bytes(tx_id, sizeof(tx_id)) != 0) {
        return;
    }
    uint8_t acc = 0;
    for (size_t i = 0; i < sizeof(tx_id); i++) {
        acc |= tx_id[i];
    }
    if (acc == 0) {
        tx_id[0] = 1;
    }

    int req_len = tailrtc_stun_build_binding_request(
        rtc->offer.remote_ufrag,
        rtc->local_ufrag,
        rtc->offer.remote_pwd,
        rtc->ice_tie_breaker,
        tx_id,
        req,
        sizeof(req));
    if (req_len <= 0) {
        return;
    }

    memcpy(rtc->stun_txs[rtc->stun_tx_next].id, tx_id, 12);
    rtc->stun_txs[rtc->stun_tx_next].dest = *dest;
    rtc->stun_txs[rtc->stun_tx_next].sent_us = tailrtc_now_us();
    rtc->stun_tx_next = (rtc->stun_tx_next + 1u) % TAILRTC_STUN_TX_RING;
    if (rtc->stun_tx_count < TAILRTC_STUN_TX_RING) {
        rtc->stun_tx_count++;
    }

    (void)tailrtc_sendto(rtc->sock, req, (size_t)req_len, 0,
                 (const struct sockaddr *)dest,
                 dest_len);
}

static void send_outbound_stun_checks(tailrtc_t *rtc)
{
    if (atomic_load_explicit(&rtc->ice_connected, memory_order_relaxed) && rtc->has_remote_addr) {
        send_stun_check_to(rtc, &rtc->remote_addr, rtc->remote_addr_len);
        for (size_t i = 0; i < rtc->pending_peer_count; i++) {
            if (!rtc->pending_peers[i].verified) {
                send_stun_check_to(rtc, &rtc->pending_peers[i].addr, rtc->pending_peers[i].len);
            }
        }
        return;
    }

    for (size_t i = 0; i < rtc->remote_candidate_count; i++) {
        send_stun_check_to(rtc, &rtc->remote_candidates[i], rtc->remote_candidate_lens[i]);
    }
}

static void drain_wake_fd(tailrtc_t *rtc)
{
#if defined(_WIN32)
    char drain[64];
    while (recv(rtc->wake_sock, drain, sizeof(drain), 0) > 0) {}
#else
    uint8_t drain[64];
    while (read(rtc->wake_pipe[0], drain, sizeof(drain)) > 0) {}
#endif
}

static void mark_ice_connected(tailrtc_t *rtc, int refresh_consent)
{
    int was_connected = atomic_load_explicit(&rtc->ice_connected, memory_order_relaxed);
    if (refresh_consent || !was_connected) rtc->last_consent_ms = tailrtc_now_ms();
    if (!was_connected) atomic_store_explicit(&rtc->ice_connected, 1, memory_order_release);
}

static int io_wait_events(tailrtc_t *rtc, int tx_backpressure, int *sock_readable)
{
    *sock_readable = 0;
#if defined(_WIN32)
    WSAPOLLFD fds[2] = {
        { rtc->sock, (SHORT)(POLLRDNORM | (tx_backpressure == 1 ? POLLWRNORM : 0)), 0 },
        { rtc->wake_sock, POLLRDNORM, 0 }
    };
    int poll_timeout_ms = (tx_backpressure == 2) ? 2 : 15;
    if (tx_backpressure == 3) {
        uint64_t w = rtc->pacer_next_wait_us;
        poll_timeout_ms = (w > 0ULL) ? (int)((w + 999ULL) / 1000ULL) : 1;
        if (poll_timeout_ms < 1) poll_timeout_ms = 1;
        if (poll_timeout_ms > 15) poll_timeout_ms = 15;
    }
    if (WSAPoll(fds, 2, poll_timeout_ms) == SOCKET_ERROR && WSAGetLastError() != WSAEINTR) return -1;
    if (fds[1].revents & POLLRDNORM) drain_wake_fd(rtc);
    *sock_readable = (fds[0].revents & POLLRDNORM) != 0;
    return 0;
#else
    if (tx_backpressure == 3 && rtc->pacer_next_wait_us > 0ULL && rtc->pacer_next_wait_us < 15000ULL &&
        rtc->sock >= 0 && rtc->sock < FD_SETSIZE && rtc->wake_pipe[0] >= 0 && rtc->wake_pipe[0] < FD_SETSIZE) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(rtc->sock, &rfds);
        FD_SET(rtc->wake_pipe[0], &rfds);
        int max_fd = (rtc->sock > rtc->wake_pipe[0]) ? rtc->sock : rtc->wake_pipe[0];
        struct timeval tv = { 0, (suseconds_t)rtc->pacer_next_wait_us };
        int sr = select(max_fd + 1, &rfds, NULL, NULL, &tv);
        if (sr < 0 && errno != EINTR) return -1;
        if (sr > 0) {
            if (FD_ISSET(rtc->wake_pipe[0], &rfds)) drain_wake_fd(rtc);
            *sock_readable = FD_ISSET(rtc->sock, &rfds) != 0;
        }
        return 0;
    }
    struct pollfd fds[2] = {
        { rtc->sock, (short)(POLLIN | (tx_backpressure == 1 ? POLLOUT : 0)), 0 },
        { rtc->wake_pipe[0], POLLIN, 0 }
    };
    int poll_timeout_ms = (tx_backpressure == 3) ? 1 : ((tx_backpressure == 2) ? 2 : 15);
    if (poll(fds, 2, poll_timeout_ms) < 0 && errno != EINTR) return -1;
    if (fds[1].revents & POLLIN) drain_wake_fd(rtc);
    *sock_readable = (fds[0].revents & POLLIN) != 0;
    return 0;
#endif
}

static int handle_rx_stun(tailrtc_t *rtc, const uint8_t *rx_buf, size_t n,
                          const struct sockaddr_storage *from, socklen_t from_len)
{
    uint8_t stun_resp[128];
    int is_req = 0, use_cand = 0, is_resp = 0, matched_tx_idx = -1, stun_err = 0;
    int rlen = tailrtc_stun_handle_packet(
        rx_buf, n, (const struct sockaddr *)from,
        rtc->local_ufrag, rtc->local_pwd, rtc->offer.remote_ufrag, rtc->offer.remote_pwd,
        rtc->stun_txs, rtc->stun_tx_count, stun_resp, sizeof(stun_resp),
        &is_req, &use_cand, &is_resp, &matched_tx_idx, &stun_err);
    if (rlen > 0) {
        (void)tailrtc_sendto(rtc->sock, stun_resp, (size_t)rlen, 0,
                             (const struct sockaddr *)from, from_len);
    }
    if (rlen < 0) return 0;

    uint64_t matched_sent_us = 0;
    if (matched_tx_idx >= 0 && (size_t)matched_tx_idx < TAILRTC_STUN_TX_RING) {
        matched_sent_us = rtc->stun_txs[matched_tx_idx].sent_us;
        memset(&rtc->stun_txs[matched_tx_idx], 0, sizeof(rtc->stun_txs[matched_tx_idx]));
    }
    if (stun_err == 403) {
        if (rtc->has_remote_addr && sockaddr_eq_storage(from, &rtc->remote_addr)) {
            notify_disconnected_once(rtc);
            (void)tailrtc_drain_tx_slab(rtc);
            return atomic_load_explicit(&rtc->stop_flag, memory_order_acquire) ? 1 : 0;
        }
        int pidx = find_pending_peer(rtc, from);
        if (pidx >= 0) remove_pending_peer(rtc, (size_t)pidx);
    } else if (is_req) {
        if (!rtc->has_remote_addr) {
            if (set_active_peer(rtc, from, from_len) == 0) {
                rtc->remote_nominated = use_cand ? 1 : 0;
                rtc->pending_peer_count = 0;
                mark_ice_connected(rtc, 0);
            }
        } else if (use_cand) {
            if (sockaddr_eq_storage(from, &rtc->remote_addr)) {
                rtc->remote_nominated = 1;
                if (atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire)) rtc->pending_peer_count = 0;
                mark_ice_connected(rtc, 0);
            } else if (!atomic_load_explicit(&rtc->ice_connected, memory_order_relaxed) ||
                       (!rtc->remote_nominated && !rtc->dtls_rx_seen &&
                        !atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire))) {
                if (set_active_peer(rtc, from, from_len) == 0) {
                    rtc->remote_nominated = 1;
                    rtc->pending_peer_count = 0;
                    mark_ice_connected(rtc, 1);
                }
            } else {
                int pidx = add_pending_peer(rtc, from, from_len);
                if (pidx >= 0 && !rtc->pending_peers[pidx].verified) send_stun_check_to(rtc, from, from_len);
            }
        }
    } else if (is_resp) {
        int pidx = -1;
        if (!rtc->has_remote_addr) {
            if (set_active_peer(rtc, from, from_len) == 0) {
                rtc->pending_peer_count = 0;
                mark_ice_connected(rtc, 1);
            }
        } else if ((pidx = find_pending_peer(rtc, from)) >= 0) {
            if (atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire)) {
                if (set_active_peer(rtc, from, from_len) == 0) {
                    rtc->remote_nominated = 1;
                    rtc->pending_peer_count = 0;
                    rtc->last_consent_ms = tailrtc_now_ms();
                }
            } else {
                rtc->pending_peers[pidx].verified = 1;
            }
        } else if (sockaddr_eq_storage(from, &rtc->remote_addr)) {
            mark_ice_connected(rtc, 1);
        }
        if (matched_sent_us > 0 && rtc->has_remote_addr && sockaddr_eq_storage(from, &rtc->remote_addr)) {
            uint64_t now_us = tailrtc_now_us();
            if (now_us >= matched_sent_us) {
                double stun_rtt_ms = (now_us > matched_sent_us)
                    ? (double)(now_us - matched_sent_us) / 1000.0 : 0.001;
                tailrtc_mutex_lock(&rtc->stats_lock);
                if (rtc->rtt_ms <= 0.0) {
                    rtc->rtt_ms = stun_rtt_ms;
                    rtc->io_rtt_ms = stun_rtt_ms;
                }
                tailrtc_mutex_unlock(&rtc->stats_lock);
                tailrtc_update_playout_delay(rtc, stun_rtt_ms);
                if (atomic_load_explicit(&rtc->connected, memory_order_acquire)) {
                    maybe_apply_initial_rtt_bwe(rtc, stun_rtt_ms);
                }
            }
        }
    }
    return 0;
}

static void handle_rx_dtls(tailrtc_t *rtc, const uint8_t *rx_buf, size_t n,
                           const struct sockaddr_storage *from, socklen_t from_len)
{
    if (atomic_load_explicit(&rtc->dtls_failed, memory_order_relaxed) ||
        !atomic_load_explicit(&rtc->ice_connected, memory_order_acquire) ||
        !rtc->has_remote_addr) {
        return;
    }
    int from_active = sockaddr_eq_storage(from, &rtc->remote_addr);
    if (!from_active && !rtc->dtls_rx_seen &&
        !atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire)) {
        int pidx = find_pending_peer(rtc, from);
        if (pidx >= 0 && rtc->pending_peers[pidx].verified &&
            set_active_peer(rtc, from, from_len) == 0) {
            remove_pending_peer(rtc, (size_t)pidx);
            rtc->remote_nominated = 1;
            rtc->last_consent_ms = tailrtc_now_ms();
            from_active = 1;
        }
    }
    if (!from_active) return;
    tailrtc_srtp_keys_t keys;
    int drc = tailrtc_dtls_feed_packet(rtc->dtls, rx_buf, n, &keys);
    if (drc >= 0) rtc->dtls_rx_seen = 1;
    if (drc == 1) on_dtls_completed(rtc, &keys);
    else if (drc == 2) drain_dtls_rx(rtc);
    else if (drc < 0) notify_disconnected_once(rtc);
}

static void *io_thread_main(void *arg)
{
    tailrtc_t *rtc = (tailrtc_t *)arg;
#if defined(__APPLE__)
    (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    tailrtc_mutex_lock(&rtc->send_lock);
    tailrtc_mutex_unlock(&rtc->send_lock);

    uint8_t rx_buf[2048];
    uint64_t last_stun_ms = 0;
    uint64_t last_dtls_tick_ms = 0;
    uint64_t last_sr_ms = 0;
    int tx_backpressure = 0;

    while (!atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
        int sock_readable = 0;
        if (io_wait_events(rtc, tx_backpressure, &sock_readable) != 0) {
            break;
        }
        if (sock_readable) {
            for (;;) {
                if (atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
                    break;
                }
                struct sockaddr_storage raw_from;
                socklen_t raw_from_len = sizeof(raw_from);
                ssize_t n = tailrtc_recvfrom(rtc->sock, rx_buf, sizeof(rx_buf), 0,
                                             (struct sockaddr *)&raw_from, &raw_from_len);
                if (n <= 0) {
#if defined(_WIN32)
                    if (n < 0 && WSAGetLastError() == WSAEMSGSIZE) {
                        continue;
                    }
#endif
                    break;
                }

                if (atomic_load_explicit(&rtc->tailscale_only, memory_order_acquire) &&
                    !tailrtc_is_tailscale_sockaddr(&raw_from)) {
                    continue;
                }

                struct sockaddr_storage from;
                socklen_t from_len = 0;
                if (tailrtc_normalize_peer_addr(rtc, &raw_from, &from, &from_len) != 0) {
                    continue;
                }

                tailrtc_pkt_kind_t kind = tailrtc_demux_packet(rx_buf, (size_t)n);
                if (kind == TAILRTC_PKT_STUN) {
                    if (handle_rx_stun(rtc, rx_buf, (size_t)n, &from, from_len)) {
                        break;
                    }
                } else if (kind == TAILRTC_PKT_DTLS) {
                    handle_rx_dtls(rtc, rx_buf, (size_t)n, &from, from_len);
                } else if (kind == TAILRTC_PKT_RTCP) {
                    tailrtc_handle_rtcp_packet(rtc, rx_buf, (size_t)n);
                }
            }
        }

        if (atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
            break;
        }

        uint64_t now = tailrtc_now_ms();

        /* RFC 7675 §5.1: 30-second STUN consent freshness — enforce BEFORE draining TX slab */
        if (atomic_load_explicit(&rtc->connected, memory_order_relaxed) &&
            rtc->last_consent_ms > 0 &&
            now > rtc->last_consent_ms &&
            (now - rtc->last_consent_ms) > 30000ULL) {
            notify_disconnected_once(rtc);
            if (atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
                break;
            }
        }

        tailrtc_drain_audio_ring(rtc);

        if (rtc->sctp && atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire)) {
            if (rtc->dtls) {
                int frc = tailrtc_dtls_flush_tx(rtc->dtls);
                if (frc < 0) {
                    notify_disconnected_once(rtc);
                } else if (frc > 0 && tailrtc_dtls_has_pending_rx(rtc->dtls)) {
                    drain_dtls_rx(rtc);
                }
            }
            if (atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire)) {
                tailrtc_sctp_tick(rtc->sctp, now);
            }
        }

        tx_backpressure = tailrtc_drain_tx_slab(rtc);

        int ice_up = atomic_load_explicit(&rtc->ice_connected, memory_order_relaxed);
        uint64_t stun_interval = !ice_up ? 50ULL :
            (has_unverified_pending_peer(rtc) ? 250ULL : 5000ULL);
        if (now - last_stun_ms >= stun_interval) {
            send_outbound_stun_checks(rtc);
            last_stun_ms = now;
        }

        if (atomic_load_explicit(&rtc->ice_connected, memory_order_relaxed) &&
            rtc->has_remote_addr &&
            !atomic_load_explicit(&rtc->dtls_connected, memory_order_relaxed) &&
            !atomic_load_explicit(&rtc->dtls_failed, memory_order_relaxed)) {
            if (now - last_dtls_tick_ms >= 25ULL) {
                tailrtc_srtp_keys_t keys;
                int drc = tailrtc_dtls_tick(rtc->dtls, &keys);
                if (drc == 1) {
                    on_dtls_completed(rtc, &keys);
                } else if (drc < 0) {
                    notify_disconnected_once(rtc);
                }
                last_dtls_tick_ms = now;
            }
        }

        if (atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
            break;
        }

        if (last_sr_ms == 0 || now - last_sr_ms >= 500ULL) {
            if (tailrtc_maybe_send_rtcp_sr(rtc) > 0 || last_sr_ms != 0) {
                last_sr_ms = now;
            }
        }
    }

    if (atomic_load_explicit(&rtc->destroy_deferred, memory_order_acquire)) {
        tailrtc_free_resources(rtc);
    }

    return NULL;
}

#if defined(_WIN32)
static DWORD WINAPI io_thread_win32(LPVOID arg)
{
    (void)io_thread_main(arg);
    return 0;
}
#endif

int tailrtc_transport_start_io(tailrtc_t *rtc)
{
    tailrtc_mutex_lock(&rtc->send_lock);
#if defined(_WIN32)
    rtc->io_thread = CreateThread(NULL, 0, io_thread_win32, rtc, 0, &rtc->io_thread_id);
    if (!rtc->io_thread) {
        tailrtc_mutex_unlock(&rtc->send_lock);
        return -6;
    }
#else
    if (pthread_create(&rtc->io_thread, NULL, io_thread_main, rtc) != 0) {
        tailrtc_mutex_unlock(&rtc->send_lock);
        return -6;
    }
#endif
    rtc->io_thread_started = 1;
    tailrtc_mutex_unlock(&rtc->send_lock);
    return 0;
}
