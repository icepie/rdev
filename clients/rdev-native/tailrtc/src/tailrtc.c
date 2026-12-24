#include "tailrtc_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#include <mswsock.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <errno.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/time.h>
#if !defined(__APPLE__)
#include <sys/random.h>
#endif
#endif

#if defined(_WIN32)
static tailrtc_once_t g_wsa_once = TAILRTC_ONCE_INIT;
static int g_wsa_status = -1;
static void wsa_init_once(void)
{
    WSADATA wsa;
    g_wsa_status = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) ? 0 : -1;
}
static int ensure_wsa_init(void)
{
    tailrtc_once(&g_wsa_once, wsa_init_once);
    return g_wsa_status;
}

static uint64_t qpc_freq_hz(void)
{
    static _Atomic uint64_t freq = 0;
    uint64_t f = atomic_load_explicit(&freq, memory_order_relaxed);
    if (f == 0) {
        LARGE_INTEGER li;
        QueryPerformanceFrequency(&li);
        f = (li.QuadPart > 0) ? (uint64_t)li.QuadPart : 10000000ULL;
        atomic_store_explicit(&freq, f, memory_order_relaxed);
    }
    return f;
}

uint64_t tailrtc_now_ms(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t f = qpc_freq_hz();
    uint64_t c = (uint64_t)now.QuadPart;
    return (c / f) * 1000ULL + ((c % f) * 1000ULL) / f;
}

uint64_t tailrtc_now_us(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t f = qpc_freq_hz();
    uint64_t c = (uint64_t)now.QuadPart;
    return (c / f) * 1000000ULL + ((c % f) * 1000000ULL) / f;
}

uint64_t tailrtc_now_unix_us(void)
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    ULARGE_INTEGER uli;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    uint64_t us1601 = uli.QuadPart / 10ULL;
    const uint64_t k_epoch_diff_us = 11644473600000000ULL;
    return (us1601 > k_epoch_diff_us) ? (us1601 - k_epoch_diff_us) : 0ULL;
}
#else
uint64_t tailrtc_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

uint64_t tailrtc_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

uint64_t tailrtc_now_unix_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
}
#endif

static int random_alnum(char *out, size_t count)
{
    static const char k_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    uint8_t raw[64];
    size_t n = count < sizeof(raw) ? count : sizeof(raw);
    if (tailrtc_random_bytes(raw, n) != 0) {
        out[0] = '\0';
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        out[i] = k_chars[raw[i] % (sizeof(k_chars) - 1u)];
    }
    out[n] = '\0';
    return 0;
}

static void set_nonblocking(tailrtc_sock_t fd)
{
#if defined(_WIN32)
    u_long one = 1;
    (void)ioctlsocket(fd, FIONBIO, &one);
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
#endif
}

static void disable_udp_connreset(tailrtc_sock_t fd)
{
#if defined(_WIN32)
    BOOL new_behavior = FALSE;
    DWORD bytes = 0;
    (void)WSAIoctl(fd, SIO_UDP_CONNRESET, &new_behavior, sizeof(new_behavior),
                   NULL, 0, &bytes, NULL, NULL);
#else
    (void)fd;
#endif
}

static int offer_video_send_enabled(const tailrtc_sdp_offer_t *offer)
{
    if (!offer || !offer->has_video ||
        offer->video_mline_idx < 0 ||
        (size_t)offer->video_mline_idx >= offer->msection_count) {
        return 0;
    }
    tailrtc_sdp_dir_t vdir = offer->msections[offer->video_mline_idx].direction;
    return (vdir == TAILRTC_DIR_RECVONLY || vdir == TAILRTC_DIR_SENDRECV) ? 1 : 0;
}

void tailrtc_free_resources(tailrtc_t *rtc)
{
    tailrtc_srtp_t *srtp = atomic_exchange_explicit(&rtc->srtp, NULL, memory_order_acq_rel);
    if (srtp) {
        tailrtc_srtp_destroy(srtp);
    }
    if (rtc->sctp) {
        tailrtc_sctp_destroy(rtc->sctp);
        rtc->sctp = NULL;
    }
    if (rtc->dtls) {
        tailrtc_dtls_destroy(rtc->dtls);
        rtc->dtls = NULL;
    }
    if (tailrtc_sock_is_valid(rtc->sock)) {
        tailrtc_sock_close(rtc->sock);
        rtc->sock = TAILRTC_INVALID_SOCK;
    }
#if defined(_WIN32)
    if (tailrtc_sock_is_valid(rtc->wake_sock)) {
        tailrtc_sock_close(rtc->wake_sock);
        rtc->wake_sock = TAILRTC_INVALID_SOCK;
    }
#else
    if (rtc->wake_pipe[0] >= 0) {
        close(rtc->wake_pipe[0]);
        rtc->wake_pipe[0] = -1;
    }
    if (rtc->wake_pipe[1] >= 0) {
        close(rtc->wake_pipe[1]);
        rtc->wake_pipe[1] = -1;
    }
#endif

    tailrtc_mutex_destroy(&rtc->send_lock);
    tailrtc_mutex_destroy(&rtc->audio_lock);
    tailrtc_mutex_destroy(&rtc->stats_lock);
    free(rtc);
}

tailrtc_t *tailrtc_create(const tailrtc_config_t *config)
{
#if defined(_WIN32)
    if (ensure_wsa_init() != 0) {
        return NULL;
    }
#endif
    if (tailrtc_srtp_global_init() != 0) {
        return NULL;
    }

    tailrtc_t *rtc = (tailrtc_t *)calloc(1, sizeof(*rtc));
    if (!rtc) {
        return NULL;
    }
    rtc->sock = TAILRTC_INVALID_SOCK;
#if defined(_WIN32)
    rtc->wake_sock = TAILRTC_INVALID_SOCK;
#else
    rtc->wake_pipe[0] = -1;
    rtc->wake_pipe[1] = -1;
#endif
    rtc->rtx_seq = 1u;
    rtc->twcc_seq = 1u;

    if (config) {
        rtc->config = *config;
    }
    if (rtc->config.mtu == 0) {
        rtc->config.mtu = 1200u;
    }
    if (rtc->config.max_bitrate_bps == 0) {
        rtc->config.max_bitrate_bps = 25000000u;
    }
    if (rtc->config.min_bitrate_bps == 0) {
        rtc->config.min_bitrate_bps = 300000u;
    }

    tailrtc_mutex_init(&rtc->send_lock);
    tailrtc_mutex_init(&rtc->audio_lock);
    tailrtc_mutex_init(&rtc->stats_lock);
    tailrtc_slab_init(&rtc->tx_slab);

    atomic_init(&rtc->tailscale_only, rtc->config.tailscale_only ? 1 : 0);
    atomic_init(&rtc->srtp, NULL);
    atomic_init(&rtc->peer_max_dc_msg_size, 65536u);
    atomic_init(&rtc->audio_head, 0);
    atomic_init(&rtc->audio_tail, 0);
    atomic_init(&rtc->video_enabled, 0);
    atomic_init(&rtc->audio_enabled, 0);
    atomic_init(&rtc->audio_pt, 0);
    atomic_init(&rtc->audio_stereo, 0);
    rtc->sdp_version = 2u;
    atomic_init(&rtc->stop_flag, 0);
    atomic_init(&rtc->destroy_deferred, 0);
    atomic_init(&rtc->connected, 0);
    atomic_init(&rtc->ice_connected, 0);
    atomic_init(&rtc->dtls_connected, 0);
    atomic_init(&rtc->dtls_failed, 0);
    atomic_init(&rtc->disconnected_notified, 0);
    atomic_init(&rtc->desired_min_bps, rtc->config.min_bitrate_bps);
    atomic_init(&rtc->desired_max_bps, rtc->config.max_bitrate_bps);
    atomic_init(&rtc->limits_dirty, 0);

    tailrtc_bwe_init(&rtc->bwe, rtc->config.min_bitrate_bps, rtc->config.max_bitrate_bps);

    rtc->dtls = tailrtc_dtls_create();
    if (!rtc->dtls) {
        tailrtc_destroy(rtc);
        return NULL;
    }

    int dual_stack = 0;
    rtc->sock = socket(AF_INET6, SOCK_DGRAM, 0);
    if (tailrtc_sock_is_valid(rtc->sock)) {
        int v6only = 0;
        if (tailrtc_setsockopt(rtc->sock, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) == 0) {
            struct sockaddr_in6 bind6;
            memset(&bind6, 0, sizeof(bind6));
            bind6.sin6_family = AF_INET6;
            bind6.sin6_addr = in6addr_any;
            bind6.sin6_port = 0;
            if (bind(rtc->sock, (struct sockaddr *)&bind6, sizeof(bind6)) == 0) {
                socklen_t alen6 = sizeof(bind6);
                if (getsockname(rtc->sock, (struct sockaddr *)&bind6, &alen6) == 0) {
                    rtc->local_port = ntohs(bind6.sin6_port);
                    dual_stack = 1;
                }
            }
        }
        if (!dual_stack) {
            tailrtc_sock_close(rtc->sock);
            rtc->sock = TAILRTC_INVALID_SOCK;
        }
    }
    if (!dual_stack) {
        rtc->sock = socket(AF_INET, SOCK_DGRAM, 0);
        if (!tailrtc_sock_is_valid(rtc->sock)) {
            tailrtc_destroy(rtc);
            return NULL;
        }
        struct sockaddr_in bind4;
        memset(&bind4, 0, sizeof(bind4));
        bind4.sin_family = AF_INET;
        bind4.sin_addr.s_addr = htonl(INADDR_ANY);
        bind4.sin_port = 0;
        if (bind(rtc->sock, (struct sockaddr *)&bind4, sizeof(bind4)) != 0) {
            tailrtc_destroy(rtc);
            return NULL;
        }
        socklen_t alen4 = sizeof(bind4);
        if (getsockname(rtc->sock, (struct sockaddr *)&bind4, &alen4) != 0) {
            tailrtc_destroy(rtc);
            return NULL;
        }
        rtc->local_port = ntohs(bind4.sin_port);
    }
    rtc->is_dual_stack = dual_stack;
    set_nonblocking(rtc->sock);
    disable_udp_connreset(rtc->sock);
    int buf_sz = 1024 * 1024;
    (void)tailrtc_setsockopt(rtc->sock, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));
    (void)tailrtc_setsockopt(rtc->sock, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));

#if defined(_WIN32)
    rtc->wake_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (!tailrtc_sock_is_valid(rtc->wake_sock)) {
        tailrtc_destroy(rtc);
        return NULL;
    }
    struct sockaddr_in wake_addr;
    memset(&wake_addr, 0, sizeof(wake_addr));
    wake_addr.sin_family = AF_INET;
    wake_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    wake_addr.sin_port = 0;
    socklen_t wake_len = sizeof(wake_addr);
    if (bind(rtc->wake_sock, (struct sockaddr *)&wake_addr, sizeof(wake_addr)) != 0 ||
        getsockname(rtc->wake_sock, (struct sockaddr *)&wake_addr, &wake_len) != 0 ||
        connect(rtc->wake_sock, (struct sockaddr *)&wake_addr, wake_len) != 0) {
        tailrtc_destroy(rtc);
        return NULL;
    }
    set_nonblocking(rtc->wake_sock);
    disable_udp_connreset(rtc->wake_sock);
#else
    if (pipe(rtc->wake_pipe) != 0) {
        tailrtc_destroy(rtc);
        return NULL;
    }
    set_nonblocking(rtc->wake_pipe[0]);
    set_nonblocking(rtc->wake_pipe[1]);
#endif

    if (random_alnum(rtc->local_ufrag, 8) != 0 ||
        random_alnum(rtc->local_pwd, 24) != 0 ||
        tailrtc_random_bytes((uint8_t *)&rtc->ice_tie_breaker, sizeof(rtc->ice_tie_breaker)) != 0 ||
        tailrtc_random_bytes((uint8_t *)&rtc->video_ssrc, sizeof(rtc->video_ssrc)) != 0 ||
        tailrtc_random_bytes((uint8_t *)&rtc->rtx_ssrc, sizeof(rtc->rtx_ssrc)) != 0 ||
        tailrtc_random_bytes((uint8_t *)&rtc->audio_ssrc, sizeof(rtc->audio_ssrc)) != 0) {
        tailrtc_destroy(rtc);
        return NULL;
    }
    if (rtc->video_ssrc == 0) {
        rtc->video_ssrc = 0x5441494Cu;
    }
    if (rtc->rtx_ssrc == 0 || rtc->rtx_ssrc == rtc->video_ssrc) {
        rtc->rtx_ssrc = rtc->video_ssrc ^ 0xA5A55A5Au;
        if (rtc->rtx_ssrc == 0) {
            rtc->rtx_ssrc = 0x52545801u;
        }
    }
    if (rtc->audio_ssrc == 0 || rtc->audio_ssrc == rtc->video_ssrc || rtc->audio_ssrc == rtc->rtx_ssrc) {
        rtc->audio_ssrc = rtc->video_ssrc ^ 0x41554449u;
        if (rtc->audio_ssrc == 0 || rtc->audio_ssrc == rtc->video_ssrc || rtc->audio_ssrc == rtc->rtx_ssrc) {
            rtc->audio_ssrc = 0x41554401u;
        }
    }

    return rtc;
}

void tailrtc_destroy(tailrtc_t *rtc)
{
    if (!rtc) {
        return;
    }

    atomic_store_explicit(&rtc->stop_flag, 1, memory_order_release);
    tailrtc_wake_io_thread(rtc);

    if (rtc->io_thread_started) {
#if defined(_WIN32)
        if (GetCurrentThreadId() == rtc->io_thread_id) {
            atomic_store_explicit(&rtc->destroy_deferred, 1, memory_order_release);
            rtc->io_thread_started = 0;
            CloseHandle(rtc->io_thread);
            rtc->io_thread = NULL;
            return;
        }
        WaitForSingleObject(rtc->io_thread, INFINITE);
        CloseHandle(rtc->io_thread);
        rtc->io_thread = NULL;
        rtc->io_thread_started = 0;
#else
        if (pthread_equal(pthread_self(), rtc->io_thread)) {
            atomic_store_explicit(&rtc->destroy_deferred, 1, memory_order_release);
            rtc->io_thread_started = 0;
            (void)pthread_detach(rtc->io_thread);
            return;
        }
        pthread_join(rtc->io_thread, NULL);
        rtc->io_thread_started = 0;
#endif
    }

    tailrtc_free_resources(rtc);
}

void tailrtc_set_preferred_codec(tailrtc_t *rtc, const char *codec)
{
    if (!rtc) {
        return;
    }
    if (!codec || codec[0] == '\0') {
        rtc->preferred_codec[0] = '\0';
        return;
    }
    size_t n = strlen(codec);
    if (n >= sizeof(rtc->preferred_codec)) {
        n = sizeof(rtc->preferred_codec) - 1u;
    }
    memcpy(rtc->preferred_codec, codec, n);
    rtc->preferred_codec[n] = '\0';
}

void tailrtc_set_prefer_h265_main10(tailrtc_t *rtc, int enabled)
{
    if (!rtc) {
        return;
    }
    rtc->prefer_h265_main10 = enabled ? 1 : 0;
}

void tailrtc_set_tailscale_only(tailrtc_t *rtc, int enabled)
{
    if (!rtc) {
        return;
    }
    int v = enabled ? 1 : 0;
    rtc->config.tailscale_only = v;
    atomic_store_explicit(&rtc->tailscale_only, v, memory_order_release);
}

void tailrtc_set_bitrate_limits(tailrtc_t *rtc, uint32_t min_bps, uint32_t max_bps)
{
    if (!rtc) {
        return;
    }
    if (min_bps > 0) {
        atomic_store_explicit(&rtc->desired_min_bps, min_bps, memory_order_release);
    }
    if (max_bps > 0) {
        atomic_store_explicit(&rtc->desired_max_bps, max_bps, memory_order_release);
    }
    atomic_store_explicit(&rtc->limits_dirty, 1, memory_order_release);
    tailrtc_wake_io_thread(rtc);
}

static int generate_session_answer(const tailrtc_t *rtc,
                                   const tailrtc_sdp_offer_t *offer,
                                   int accept_audio,
                                   int accept_application,
                                   const char *const *host_ips,
                                   size_t host_ip_count,
                                   char *answer_buf,
                                   size_t answer_cap)
{
    tailrtc_sdp_answer_params_t ap;
    memset(&ap, 0, sizeof(ap));
    ap.offer = offer;
    ap.local_ufrag = rtc->local_ufrag;
    ap.local_pwd = rtc->local_pwd;
    ap.local_fingerprint = tailrtc_dtls_fingerprint(rtc->dtls);
    ap.local_is_dtls_server = rtc->local_is_dtls_server;
    ap.video_ssrc = rtc->video_ssrc;
    ap.rtx_ssrc = rtc->rtx_ssrc;
    ap.audio_ssrc = rtc->audio_ssrc;
    ap.accept_audio = accept_audio;
    ap.accept_application = accept_application;
    ap.sdp_version = rtc->sdp_version;
    ap.local_port = rtc->local_port;
    ap.host_ips = host_ips;
    ap.host_ip_count = host_ip_count;
    return tailrtc_sdp_generate_answer(&ap, answer_buf, answer_cap);
}

int tailrtc_handle_offer(tailrtc_t *rtc,
                         const char *offer_sdp,
                         const char *const *host_ips,
                         size_t host_ip_count,
                         char *answer_buf,
                         size_t answer_cap)
{
    if (!rtc || !offer_sdp || !host_ips || host_ip_count == 0 || !answer_buf || answer_cap < 256) {
        return -1;
    }
    if (rtc->has_offer) {
        return -2;
    }

    const char *pref = rtc->preferred_codec[0] ? rtc->preferred_codec : NULL;
    if (rtc->prefer_h265_main10 && pref &&
        (strcasecmp(pref, "H265") == 0 || strcasecmp(pref, "HEVC") == 0)) {
        pref = "H265-MAIN10";
    }
    if (tailrtc_sdp_parse_offer_ex(offer_sdp, pref, &rtc->offer) != 0) {
        return -3;
    }

#if defined(TAILRTC_DTLS_SERVER_ONLY)
    if (rtc->offer.remote_setup == TAILRTC_SETUP_PASSIVE) {
        return -3;
    }
    rtc->local_is_dtls_server = 1;
#else
    rtc->local_is_dtls_server = (rtc->offer.remote_setup == TAILRTC_SETUP_PASSIVE) ? 0 : 1;
#endif

    int tailscale_only = atomic_load_explicit(&rtc->tailscale_only, memory_order_acquire);
    rtc->remote_candidate_count = 0;
    for (size_t i = 0; i < rtc->offer.candidate_count && rtc->remote_candidate_count < TAILRTC_MAX_CANDIDATES; i++) {
        struct sockaddr_storage raw;
        memset(&raw, 0, sizeof(raw));
        struct in_addr a4;
        struct in6_addr a6;
        if (inet_pton(AF_INET, rtc->offer.candidates[i].ip, &a4) == 1) {
            struct sockaddr_in *sa4 = (struct sockaddr_in *)&raw;
            sa4->sin_family = AF_INET;
            sa4->sin_port = htons(rtc->offer.candidates[i].port);
            sa4->sin_addr = a4;
        } else if (inet_pton(AF_INET6, rtc->offer.candidates[i].ip, &a6) == 1) {
            struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&raw;
            sa6->sin6_family = AF_INET6;
            sa6->sin6_port = htons(rtc->offer.candidates[i].port);
            sa6->sin6_addr = a6;
        } else {
            continue;
        }
        if (tailscale_only && !tailrtc_is_tailscale_sockaddr(&raw)) {
            continue;
        }
        struct sockaddr_storage norm;
        socklen_t norm_len = 0;
        if (tailrtc_normalize_peer_addr(rtc, &raw, &norm, &norm_len) == 0) {
            rtc->remote_candidates[rtc->remote_candidate_count] = norm;
            rtc->remote_candidate_lens[rtc->remote_candidate_count] = norm_len;
            rtc->remote_candidate_count++;
        }
    }

    uint16_t max_payload = rtc->config.mtu > 40 ? (uint16_t)(rtc->config.mtu - 20u) : 1180u;
    if (max_payload > 1180u) {
        max_payload = 1180u;
    }
    tailrtc_rtp_sender_init(&rtc->rtp_sender, rtc->video_ssrc, rtc->offer.video_pt, max_payload);
    tailrtc_rtp_sender_set_playout_delay(&rtc->rtp_sender, rtc->offer.playout_delay_ext_id);
    tailrtc_rtp_sender_set_twcc(&rtc->rtp_sender, rtc->offer.twcc_ext_id);
    tailrtc_rtp_sender_init(&rtc->audio_rtp_sender, rtc->audio_ssrc, rtc->offer.audio_pt, 1200u);

    atomic_store_explicit(&rtc->video_enabled, offer_video_send_enabled(&rtc->offer), memory_order_release);

    int audio_enabled = tailrtc_sdp_audio_send_enabled(&rtc->offer);
    if (audio_enabled) {
        atomic_store_explicit(&rtc->audio_pt, rtc->offer.audio_pt, memory_order_release);
        atomic_store_explicit(&rtc->audio_stereo, rtc->offer.audio_stereo, memory_order_release);
        atomic_store_explicit(&rtc->audio_enabled, 1, memory_order_release);
    }

    if (rtc->sctp) {
        tailrtc_sctp_destroy(rtc->sctp);
        rtc->sctp = NULL;
    }

    if (rtc->offer.has_application) {
        uint32_t max_dc = rtc->offer.max_message_size ? rtc->offer.max_message_size : 65536u;
        if (max_dc > TAILRTC_SCTP_MAX_MSG_SIZE) {
            max_dc = TAILRTC_SCTP_MAX_MSG_SIZE;
        }
        atomic_store_explicit(&rtc->peer_max_dc_msg_size, max_dc, memory_order_release);

        tailrtc_sctp_config_t scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.local_port = rtc->offer.sctp_port ? rtc->offer.sctp_port : 5000u;
        scfg.remote_port = rtc->offer.sctp_port ? rtc->offer.sctp_port : 5000u;
        scfg.is_client = rtc->local_is_dtls_server ? 0 : 1;
        scfg.cb_ctx = rtc;
        scfg.send_cb = tailrtc_sctp_dtls_send_cb;
        scfg.on_dc_open = tailrtc_sctp_dc_open_cb;
        scfg.on_dc_message = tailrtc_sctp_dc_msg_cb;
        rtc->sctp = tailrtc_sctp_create(&scfg);
        if (!rtc->sctp) {
            return -4;
        }
    }

    /* Apply any pre-negotiation bitrate limits before I/O thread starts */
    uint32_t init_min = atomic_load_explicit(&rtc->desired_min_bps, memory_order_acquire);
    uint32_t init_max = atomic_load_explicit(&rtc->desired_max_bps, memory_order_acquire);
    tailrtc_bwe_init(&rtc->bwe, init_min, init_max);
    atomic_store_explicit(&rtc->limits_dirty, 0, memory_order_release);

    if (tailrtc_dtls_start(rtc->dtls,
                           rtc->local_is_dtls_server,
                           rtc->offer.remote_fingerprint,
                           tailrtc_dtls_udp_send_cb,
                           rtc) != 0) {
        if (rtc->sctp) {
            tailrtc_sctp_destroy(rtc->sctp);
            rtc->sctp = NULL;
        }
        return -4;
    }

    if (generate_session_answer(rtc, &rtc->offer, audio_enabled,
                                rtc->offer.has_application ? 1 : 0,
                                host_ips, host_ip_count,
                                answer_buf, answer_cap) != 0) {
        if (rtc->sctp) {
            tailrtc_sctp_destroy(rtc->sctp);
            rtc->sctp = NULL;
        }
        return -5;
    }

    tailrtc_mutex_lock(&rtc->stats_lock);
    rtc->negotiated_codec = rtc->offer.video_codec;
    rtc->negotiated_video_pt = rtc->offer.video_pt;
    rtc->negotiated_rtx_pt = rtc->offer.rtx_pt;
    rtc->negotiated_twcc_ext_id = rtc->offer.twcc_ext_id;
    rtc->available_outgoing_bitrate_bps = rtc->bwe.target_bps;
    rtc->target_bitrate_bps = rtc->bwe.target_bps;
    memcpy(rtc->negotiated_profile_level_id,
           rtc->offer.h264_profile_level_id,
           sizeof(rtc->negotiated_profile_level_id));
    memcpy(rtc->negotiated_fmtp,
           rtc->offer.video_fmtp,
           sizeof(rtc->negotiated_fmtp));
    rtc->negotiated_h265_profile_id = rtc->offer.h265_profile_id;
    tailrtc_mutex_unlock(&rtc->stats_lock);

    rtc->has_offer = 1;

    return tailrtc_transport_start_io(rtc);
}

int tailrtc_renegotiate_offer(tailrtc_t *rtc,
                              const char *offer_sdp,
                              const char *const *host_ips,
                              size_t host_ip_count,
                              char *answer_buf,
                              size_t answer_cap)
{
    if (!rtc || !offer_sdp || !host_ips || host_ip_count == 0 || !answer_buf || answer_cap < 256) {
        return -1;
    }
    if (!rtc->has_offer || atomic_load_explicit(&rtc->stop_flag, memory_order_acquire)) {
        return -2;
    }

    const char *pref = rtc->offer.has_video
        ? (rtc->offer.video_codec == TAILRTC_CODEC_H265
            ? (rtc->offer.h265_profile_id == 2 ? "H265-MAIN10" : "H265")
            : "H264")
        : (rtc->preferred_codec[0] ? rtc->preferred_codec : NULL);
    tailrtc_sdp_offer_t new_offer;
    if (tailrtc_sdp_parse_offer_ex(offer_sdp, pref, &new_offer) != 0) {
        return -3;
    }

    if (new_offer.has_video && rtc->offer.has_video) {
        if (strcmp(new_offer.video_mid, rtc->offer.video_mid) != 0 ||
            new_offer.video_codec != rtc->offer.video_codec ||
            new_offer.video_pt != rtc->offer.video_pt ||
            (rtc->offer.rtx_pt != 0 && new_offer.rtx_pt != rtc->offer.rtx_pt)) {
            return -4;
        }
    }

    /* Keep existing video RTP header extensions/feedback consistent with the live sender */
    new_offer.h264_pt = rtc->offer.h264_pt;
    memcpy(new_offer.h264_profile_level_id, rtc->offer.h264_profile_level_id,
           sizeof(new_offer.h264_profile_level_id));
    memcpy(new_offer.video_fmtp, rtc->offer.video_fmtp, sizeof(new_offer.video_fmtp));
    new_offer.h265_profile_id = rtc->offer.h265_profile_id;
    new_offer.playout_delay_ext_id = rtc->offer.playout_delay_ext_id;
    new_offer.twcc_ext_id = rtc->offer.twcc_ext_id;
    new_offer.fb_nack = rtc->offer.fb_nack;
    new_offer.fb_nack_pli = rtc->offer.fb_nack_pli;
    new_offer.fb_ccm_fir = rtc->offer.fb_ccm_fir;
    new_offer.fb_transport_cc = rtc->offer.fb_transport_cc;

    rtc->sdp_version++;

    int audio_enabled = tailrtc_sdp_audio_send_enabled(&new_offer);
    if (generate_session_answer(rtc, &new_offer, audio_enabled,
                                (new_offer.has_application && rtc->sctp != NULL) ? 1 : 0,
                                host_ips, host_ip_count,
                                answer_buf, answer_cap) != 0) {
        return -5;
    }

    if (new_offer.has_application) {
        uint32_t max_dc = new_offer.max_message_size ? new_offer.max_message_size : 65536u;
        if (max_dc > TAILRTC_SCTP_MAX_MSG_SIZE) {
            max_dc = TAILRTC_SCTP_MAX_MSG_SIZE;
        }
        atomic_store_explicit(&rtc->peer_max_dc_msg_size, max_dc, memory_order_release);
    }

    atomic_store_explicit(&rtc->video_enabled, offer_video_send_enabled(&new_offer), memory_order_release);

    if (audio_enabled) {
        atomic_store_explicit(&rtc->audio_pt, new_offer.audio_pt, memory_order_release);
        atomic_store_explicit(&rtc->audio_stereo, new_offer.audio_stereo, memory_order_release);
        atomic_store_explicit(&rtc->audio_enabled, 1, memory_order_release);
    } else {
        atomic_store_explicit(&rtc->audio_enabled, 0, memory_order_release);
        atomic_store_explicit(&rtc->audio_pt, 0u, memory_order_release);
        atomic_store_explicit(&rtc->audio_stereo, 0, memory_order_release);
    }

    return 0;
}

void tailrtc_get_stats(tailrtc_t *rtc, tailrtc_stats_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!rtc) {
        return;
    }

    out->connected = atomic_load_explicit(&rtc->connected, memory_order_acquire);
    out->ice_connected = atomic_load_explicit(&rtc->ice_connected, memory_order_acquire);
    out->dtls_connected = atomic_load_explicit(&rtc->dtls_connected, memory_order_acquire);
    out->slab_drops = atomic_load_explicit(&rtc->tx_slab.drops, memory_order_relaxed);
    out->negotiated_audio_pt = atomic_load_explicit(&rtc->audio_pt, memory_order_acquire);
    out->audio_enabled = atomic_load_explicit(&rtc->audio_enabled, memory_order_acquire);
    out->audio_stereo = atomic_load_explicit(&rtc->audio_stereo, memory_order_acquire);
    out->sctp_connected = rtc->sctp ? tailrtc_sctp_is_established(rtc->sctp) : 0;
    out->datachannel_open = rtc->sctp ? tailrtc_sctp_is_dc_open(rtc->sctp) : 0;

    tailrtc_mutex_lock(&rtc->stats_lock);
    out->packets_sent = rtc->packets_sent;
    out->bytes_sent = rtc->bytes_sent;
    out->frames_sent = rtc->frames_sent;
    out->keyframes_sent = rtc->keyframes_sent;
    out->pli_count = rtc->pli_count;
    out->fir_count = rtc->fir_count;
    out->nack_count = rtc->nack_count;
    out->retransmitted_packets_sent = rtc->retransmitted_packets_sent;
    out->retransmitted_bytes_sent = rtc->retransmitted_bytes_sent;
    out->rtcp_sr_sent = rtc->rtcp_sr_sent;
    out->rtcp_rr_received = rtc->rtcp_rr_received;
    out->audio_packets_sent = rtc->audio_packets_sent;
    out->audio_bytes_sent = rtc->audio_bytes_sent;
    out->rtt_ms = rtc->rtt_ms;
    out->available_outgoing_bitrate_bps = rtc->available_outgoing_bitrate_bps;
    out->target_bitrate_bps = rtc->target_bitrate_bps;
    out->negotiated_codec = rtc->negotiated_codec;
    out->negotiated_video_pt = rtc->negotiated_video_pt;
    out->negotiated_rtx_pt = rtc->negotiated_rtx_pt;
    out->negotiated_twcc_ext_id = rtc->negotiated_twcc_ext_id;
    memcpy(out->negotiated_profile_level_id, rtc->negotiated_profile_level_id,
           sizeof(out->negotiated_profile_level_id));
    memcpy(out->negotiated_fmtp, rtc->negotiated_fmtp,
           sizeof(out->negotiated_fmtp));
    out->negotiated_h265_profile_id = rtc->negotiated_h265_profile_id;
    tailrtc_mutex_unlock(&rtc->stats_lock);
}

uint16_t tailrtc_local_port(const tailrtc_t *rtc)
{
    return rtc ? rtc->local_port : 0;
}
