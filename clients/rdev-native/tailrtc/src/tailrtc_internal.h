#ifndef TAILRTC_INTERNAL_H
#define TAILRTC_INTERNAL_H

#include "tailrtc.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tailrtc_platform.h"

static inline uint16_t tailrtc_rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t tailrtc_rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

static inline void tailrtc_wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static inline void tailrtc_wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/* ---- Slab ring buffer (zero malloc on hot RTP send path) ---- */
#define TAILRTC_SLAB_SLOTS 2048u
#define TAILRTC_SLAB_MASK  (TAILRTC_SLAB_SLOTS - 1u)
#define TAILRTC_SLAB_SLOT_SIZE 1500u

typedef struct tailrtc_slab_slot_s {
    _Alignas(4) uint8_t data[TAILRTC_SLAB_SLOT_SIZE];
    uint16_t len;
    uint8_t hdr_len;
    uint8_t twcc_offset; /* 0 if no TWCC ext, else byte offset of 2-byte BE twcc_seq */
    uint64_t enqueue_ms;
} tailrtc_slab_slot_t;

_Static_assert(_Alignof(tailrtc_slab_slot_t) >= 4 &&
               (sizeof(tailrtc_slab_slot_t) % 4) == 0 &&
               (offsetof(tailrtc_slab_slot_t, data) % 4) == 0,
               "tailrtc_slab_slot_t must be 4-byte aligned for SRTP");

typedef struct tailrtc_slab_s {
    tailrtc_slab_slot_t slots[TAILRTC_SLAB_SLOTS];
    _Atomic uint32_t head; /* producer write index */
    _Atomic uint32_t tail; /* consumer read index */
    _Atomic uint64_t drops;
} tailrtc_slab_t;

void tailrtc_slab_init(tailrtc_slab_t *slab);
uint8_t *tailrtc_slab_acquire_write(tailrtc_slab_t *slab, uint32_t *out_idx);
void tailrtc_slab_commit_write(tailrtc_slab_t *slab, uint32_t idx, uint16_t len, uint64_t enqueue_ms);
void tailrtc_slab_commit_write_ex(tailrtc_slab_t *slab,
                                  uint32_t idx,
                                  uint16_t len,
                                  uint8_t hdr_len,
                                  uint8_t twcc_offset,
                                  uint64_t enqueue_ms);
const uint8_t *tailrtc_slab_peek_read(tailrtc_slab_t *slab, uint32_t *out_idx, uint16_t *out_len, uint64_t *out_enqueue_ms);
tailrtc_slab_slot_t *tailrtc_slab_peek_slot(tailrtc_slab_t *slab, uint32_t *out_idx);
void tailrtc_slab_release_read(tailrtc_slab_t *slab, uint32_t idx);
uint32_t tailrtc_slab_used(const tailrtc_slab_t *slab);

/* ---- SDP Parser & Answer Generator ---- */
#define TAILRTC_MAX_CANDIDATES 16
#define TAILRTC_MAX_MSECTIONS 8

typedef enum {
    TAILRTC_SETUP_ACTPASS = 0,
    TAILRTC_SETUP_ACTIVE,
    TAILRTC_SETUP_PASSIVE
} tailrtc_setup_t;

typedef struct tailrtc_sdp_candidate_s {
    char ip[64];
    uint16_t port;
} tailrtc_sdp_candidate_t;

typedef enum {
    TAILRTC_DIR_SENDRECV = 0,
    TAILRTC_DIR_RECVONLY,
    TAILRTC_DIR_SENDONLY,
    TAILRTC_DIR_INACTIVE
} tailrtc_sdp_dir_t;

typedef struct tailrtc_sdp_msection_s {
    char kind[16];      /* "video", "audio", "application" */
    char proto[32];     /* "UDP/TLS/RTP/SAVPF", "UDP/DTLS/SCTP", etc. */
    char first_fmt[32]; /* first payload token for rejected m-lines */
    char mid[32];
    uint16_t port;      /* offered port (0 if rejected or bundle-only) */
    int bundle_only;    /* 1 if a=bundle-only present */
    tailrtc_sdp_dir_t direction;
} tailrtc_sdp_msection_t;

typedef struct tailrtc_sdp_offer_s {
    char remote_ufrag[257];
    char remote_pwd[257];
    char remote_fingerprint[128]; /* "AA:BB:..." uppercase hex */
    tailrtc_setup_t remote_setup;

    int has_video;
    char video_mid[32];
    tailrtc_video_codec_t video_codec;
    uint8_t video_pt;
    uint8_t h264_pt; /* mirrors video_pt when codec == H264 */
    uint8_t rtx_pt;  /* 0 if RTX not offered for selected video_pt */
    char h264_profile_level_id[16];
    int h264_packetization_mode;
    int h265_profile_id;
    char video_fmtp[128]; /* raw fmtp for H.265 (or H.264) */

    int rtcp_mux;
    int fb_nack;
    int fb_nack_pli;
    int fb_ccm_fir;
    int fb_transport_cc;
    uint8_t playout_delay_ext_id; /* 1..14 if negotiated, 0 if absent */
    uint8_t twcc_ext_id;          /* 1..14 if negotiated, 0 if absent */

    int has_audio;
    char audio_mid[32];
    uint8_t audio_pt; /* Opus payload type (opus/48000/2) */
    int audio_stereo; /* 1 if stereo=1 / sprop-stereo=1 offered */
    char audio_fmtp[128];

    int has_application;
    char app_mid[32];
    uint16_t sctp_port;
    uint32_t max_message_size;

    int video_mline_idx;
    int audio_mline_idx;
    int app_mline_idx;

    tailrtc_sdp_msection_t msections[TAILRTC_MAX_MSECTIONS];
    size_t msection_count;

    char bundle_mids[TAILRTC_MAX_MSECTIONS][32];
    size_t bundle_mid_count;

    tailrtc_sdp_candidate_t candidates[TAILRTC_MAX_CANDIDATES];
    size_t candidate_count;
} tailrtc_sdp_offer_t;

typedef struct tailrtc_sdp_answer_params_s {
    const tailrtc_sdp_offer_t *offer;
    const char *local_ufrag;
    const char *local_pwd;
    const char *local_fingerprint;
    int local_is_dtls_server;
    uint32_t video_ssrc;
    uint32_t rtx_ssrc;
    uint32_t audio_ssrc;
    int accept_audio;
    int accept_application;
    uint32_t sdp_version;
    uint16_t local_port;
    const char *const *host_ips;
    size_t host_ip_count;
} tailrtc_sdp_answer_params_t;

int tailrtc_sdp_parse_offer(const char *sdp, tailrtc_sdp_offer_t *out);
int tailrtc_sdp_parse_offer_ex(const char *sdp, const char *preferred_codec, tailrtc_sdp_offer_t *out);
int tailrtc_sdp_audio_send_enabled(const tailrtc_sdp_offer_t *offer);
int tailrtc_sdp_generate_answer(const tailrtc_sdp_answer_params_t *params,
                                char *out_buf,
                                size_t out_cap);

/* ---- ICE / STUN ---- */
typedef enum {
    TAILRTC_PKT_UNKNOWN = 0,
    TAILRTC_PKT_STUN,
    TAILRTC_PKT_DTLS,
    TAILRTC_PKT_RTP,
    TAILRTC_PKT_RTCP
} tailrtc_pkt_kind_t;

tailrtc_pkt_kind_t tailrtc_demux_packet(const uint8_t *buf, size_t len);
uint32_t tailrtc_crc32(const uint8_t *data, size_t len);

typedef struct tailrtc_stun_tx_s {
    uint8_t id[12];
    struct sockaddr_storage dest;
    uint64_t sent_us;
} tailrtc_stun_tx_t;

int tailrtc_sockaddr_eq(const struct sockaddr *a, const struct sockaddr *b);

int tailrtc_stun_build_binding_response(const uint8_t tx_id[12],
                                        const struct sockaddr *mapped_addr,
                                        const char *local_pwd,
                                        int use_sha256,
                                        uint8_t *out_buf,
                                        size_t out_cap);

int tailrtc_stun_handle_packet(const uint8_t *pkt,
                               size_t pkt_len,
                               const struct sockaddr *from,
                               const char *local_ufrag,
                               const char *local_pwd,
                               const char *remote_ufrag,
                               const char *remote_pwd,
                               const tailrtc_stun_tx_t *expected_txs,
                               size_t expected_tx_count,
                               uint8_t *resp_buf,
                               size_t resp_cap,
                               int *out_is_binding_request,
                               int *out_use_candidate,
                               int *out_is_binding_response,
                               int *out_matched_tx_idx,
                               int *out_error_code);

int tailrtc_stun_build_binding_request(const char *remote_ufrag,
                                       const char *local_ufrag,
                                       const char *remote_pwd,
                                       uint64_t tie_breaker,
                                       const uint8_t tx_id[12],
                                       uint8_t *out_buf,
                                       size_t out_cap);

/* ---- DTLS ---- */
#define TAILRTC_SRTP_AES128_CM_HMAC_SHA1_80 0x0001u

typedef struct tailrtc_dtls_s tailrtc_dtls_t;

typedef int (*tailrtc_dtls_send_cb_t)(void *ctx, const uint8_t *buf, size_t len);

typedef struct tailrtc_srtp_keys_s {
    uint16_t profile; /* TAILRTC_SRTP_AES128_CM_HMAC_SHA1_80 */
    uint8_t local_key[32];
    size_t local_key_len; /* key + salt */
    uint8_t remote_key[32];
    size_t remote_key_len; /* key + salt */
} tailrtc_srtp_keys_t;

tailrtc_dtls_t *tailrtc_dtls_create(void);
void tailrtc_dtls_destroy(tailrtc_dtls_t *dtls);
const char *tailrtc_dtls_fingerprint(const tailrtc_dtls_t *dtls);

int tailrtc_dtls_start(tailrtc_dtls_t *dtls,
                       int is_server,
                       const char *expected_remote_fp,
                       tailrtc_dtls_send_cb_t send_cb,
                       void *send_ctx);

int tailrtc_dtls_feed_packet(tailrtc_dtls_t *dtls,
                             const uint8_t *buf,
                             size_t len,
                             tailrtc_srtp_keys_t *out_keys);

int tailrtc_dtls_tick(tailrtc_dtls_t *dtls, tailrtc_srtp_keys_t *out_keys);

int tailrtc_dtls_is_connected(const tailrtc_dtls_t *dtls);
int tailrtc_dtls_send_close_notify(tailrtc_dtls_t *dtls);
int tailrtc_dtls_read_app_data(tailrtc_dtls_t *dtls, uint8_t *out_buf, size_t out_cap);
int tailrtc_dtls_write_app_data(tailrtc_dtls_t *dtls, const uint8_t *buf, size_t len);
int tailrtc_dtls_flush_tx(tailrtc_dtls_t *dtls);
int tailrtc_dtls_has_pending_rx(const tailrtc_dtls_t *dtls);

/* ---- Pure C11 RFC 3711 SRTP / SRTCP (Mbed TLS AES-128-CTR + HMAC-SHA1-80) ---- */
typedef struct tailrtc_srtp_s tailrtc_srtp_t;

int tailrtc_srtp_global_init(void);
tailrtc_srtp_t *tailrtc_srtp_create(const tailrtc_srtp_keys_t *keys);
void tailrtc_srtp_destroy(tailrtc_srtp_t *srtp);

int tailrtc_srtp_protect_rtp(tailrtc_srtp_t *srtp, uint8_t *buf, int *len_io, int max_cap);
int tailrtc_srtp_unprotect_rtp(tailrtc_srtp_t *srtp, uint8_t *buf, int *len_io);
int tailrtc_srtp_protect_rtcp(tailrtc_srtp_t *srtp, uint8_t *buf, int *len_io, int max_cap);
int tailrtc_srtp_unprotect_rtcp(tailrtc_srtp_t *srtp, uint8_t *buf, int *len_io);

/* ---- RTP / RTCP (RFC 6184 H.264, RFC 7798 H.265, RFC 4585 NACK, RFC 4588 RTX) ---- */
typedef struct tailrtc_rtp_sender_s {
    uint32_t ssrc;
    uint16_t seq;
    uint8_t pt;
    uint8_t playout_delay_ext_id; /* 1..14 to emit RFC 8285 playout-delay ext, 0 = disabled */
    uint8_t twcc_ext_id;          /* 1..14 to emit RFC 8285 transport-wide-cc ext, 0 = disabled */
    uint16_t max_payload;         /* e.g. 1180 */
    atomic_uint playout_delay_packed; /* (min_10ms << 12) | max_10ms */
    uint32_t packets_sent;
    uint32_t octets_sent;
    uint32_t last_rtp_ts;
    uint64_t last_rtp_mono_ms;
} tailrtc_rtp_sender_t;

void tailrtc_rtp_sender_init(tailrtc_rtp_sender_t *sender,
                             uint32_t ssrc,
                             uint8_t pt,
                             uint16_t max_payload);

void tailrtc_rtp_sender_set_playout_delay(tailrtc_rtp_sender_t *sender,
                                          uint8_t ext_id);

void tailrtc_rtp_sender_set_playout_delay_bounds(tailrtc_rtp_sender_t *sender,
                                                 unsigned min_10ms,
                                                 unsigned max_10ms);

void tailrtc_rtp_sender_update_playout_delay(tailrtc_rtp_sender_t *sender,
                                             double rtt_ms);

void tailrtc_rtp_sender_set_twcc(tailrtc_rtp_sender_t *sender,
                                 uint8_t ext_id);

size_t tailrtc_rtp_sender_header_len(const tailrtc_rtp_sender_t *sender);
uint8_t tailrtc_rtp_sender_twcc_offset(const tailrtc_rtp_sender_t *sender);
size_t tailrtc_rtp_effective_max_payload(const tailrtc_rtp_sender_t *sender);

typedef struct tailrtc_nal_cursor_s {
    const uint8_t *buf;
    size_t len;
    size_t off;
    int is_avcc;
} tailrtc_nal_cursor_t;

int tailrtc_nal_next(tailrtc_nal_cursor_t *cur, const uint8_t **out_ptr, size_t *out_len);

typedef uint8_t *(*tailrtc_rtp_acquire_buf_t)(void *ctx, size_t *out_cap);
typedef int (*tailrtc_rtp_commit_buf_t)(void *ctx, size_t pkt_len);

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
                                 void *ctx);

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
                                 void *ctx);

/* Builds an RFC 4588 RTX packet from an unencrypted original RTP packet.
 * Returns total unencrypted RTX packet length, or <0 on error. */
int tailrtc_rtp_build_rtx_packet(const uint8_t *orig_pkt,
                                 size_t orig_hdr_len,
                                 size_t orig_payload_len,
                                 uint8_t rtx_pt,
                                 uint32_t rtx_ssrc,
                                 uint16_t rtx_seq,
                                 uint8_t twcc_offset,
                                 uint16_t twcc_seq,
                                 uint8_t *out_buf,
                                 size_t out_cap);

int tailrtc_rtcp_build_sr(const tailrtc_rtp_sender_t *sender,
                          uint64_t now_us_unix,
                          uint64_t now_ms_mono,
                          uint8_t *out_buf,
                          size_t out_cap);

int tailrtc_rtcp_build_sr_clock(const tailrtc_rtp_sender_t *sender,
                                uint32_t clock_rate_hz,
                                uint64_t now_us_unix,
                                uint64_t now_ms_mono,
                                uint8_t *out_buf,
                                size_t out_cap);

typedef struct tailrtc_rtcp_fir_state_s {
    int has_seq;
    uint8_t last_seq;
} tailrtc_rtcp_fir_state_t;

#define TAILRTC_MAX_NACK_SEQS 256u

typedef struct tailrtc_rtcp_events_s {
    int got_rr;
    int got_pli;
    int got_fir;
    int got_nack;
    int got_twcc;
    double rtt_ms; /* > 0 if computed from LSR/DLSR */
    uint16_t nack_seqs[TAILRTC_MAX_NACK_SEQS];
    size_t nack_seq_count;
    const uint8_t *twcc_pkt;
    size_t twcc_len;
} tailrtc_rtcp_events_t;

void tailrtc_rtcp_parse_compound(const uint8_t *pkt,
                                 size_t len,
                                 uint32_t local_ssrc,
                                 uint64_t now_us_unix,
                                 tailrtc_rtcp_fir_state_t *fir_state,
                                 tailrtc_rtcp_events_t *out_events);

#include "tailrtc_bwe.h"

/* ---- Pure C11 SCTP-over-DTLS (RFC 4960/8261) + DCEP (RFC 8832) ---- */
#define TAILRTC_SCTP_MAX_MSG_SIZE 262144u

typedef struct tailrtc_sctp_s tailrtc_sctp_t;

typedef int (*tailrtc_sctp_send_cb_t)(void *ctx, const uint8_t *buf, size_t len);
typedef void (*tailrtc_sctp_dc_open_cb_t)(void *ctx, uint16_t stream_id, const char *label);
typedef void (*tailrtc_sctp_dc_msg_cb_t)(void *ctx, uint16_t stream_id, uint32_t ppid,
                                         const uint8_t *data, size_t len);

typedef struct tailrtc_sctp_config_s {
    uint16_t local_port;
    uint16_t remote_port;
    int is_client; /* 1 = active initiator (DTLS client), 0 = passive (DTLS server) */
    void *cb_ctx;
    tailrtc_sctp_send_cb_t send_cb;
    tailrtc_sctp_dc_open_cb_t on_dc_open;
    tailrtc_sctp_dc_msg_cb_t on_dc_message;
} tailrtc_sctp_config_t;

uint32_t tailrtc_crc32c(const uint8_t *data, size_t len);

tailrtc_sctp_t *tailrtc_sctp_create(const tailrtc_sctp_config_t *cfg);
void tailrtc_sctp_destroy(tailrtc_sctp_t *sctp);
void tailrtc_sctp_start(tailrtc_sctp_t *sctp, uint64_t now_ms);
int tailrtc_sctp_feed_packet(tailrtc_sctp_t *sctp, const uint8_t *pkt, size_t len, uint64_t now_ms);
void tailrtc_sctp_tick(tailrtc_sctp_t *sctp, uint64_t now_ms);

/* Thread-safe enqueue for user DataChannel messages (drains on I/O thread). */
int tailrtc_sctp_enqueue_text(tailrtc_sctp_t *sctp, const char *utf8, size_t len);
int tailrtc_sctp_enqueue_binary(tailrtc_sctp_t *sctp, const uint8_t *data, size_t len);

/* Direct I/O-thread send of a message on a specific stream/PPID (used for DCEP & tests). */
int tailrtc_sctp_send_message(tailrtc_sctp_t *sctp,
                              uint16_t stream_id,
                              uint32_t ppid,
                              const uint8_t *data,
                              size_t len,
                              uint64_t now_ms);

int tailrtc_sctp_is_established(const tailrtc_sctp_t *sctp);
int tailrtc_sctp_is_dc_open(const tailrtc_sctp_t *sctp);

/* ---- Session internal state & cross-module declarations ---- */
#define TAILRTC_STUN_TX_RING 128u
#define TAILRTC_MAX_PENDING_PEERS 8u
#define TAILRTC_HISTORY_SLOTS 2048u
#define TAILRTC_HISTORY_MASK  (TAILRTC_HISTORY_SLOTS - 1u)
#define TAILRTC_AUDIO_RING_SLOTS 64u
#define TAILRTC_AUDIO_RING_MASK  (TAILRTC_AUDIO_RING_SLOTS - 1u)
#define TAILRTC_AUDIO_SLOT_MAX   TAILRTC_AUDIO_MAX_PAYLOAD

typedef struct tailrtc_pending_peer_s {
    struct sockaddr_storage addr;
    socklen_t len;
    int verified;
} tailrtc_pending_peer_t;

typedef struct tailrtc_audio_slot_s {
    _Alignas(4) uint8_t data[TAILRTC_AUDIO_SLOT_MAX];
    uint16_t len;
    uint32_t rtp_ts;
} tailrtc_audio_slot_t;

typedef struct tailrtc_rtp_hist_entry_s {
    uint16_t seq;
    uint16_t hdr_len;
    uint16_t payload_len;
    uint8_t valid;
    uint8_t twcc_offset;
    uint64_t send_ms;
    uint64_t last_rtx_ms;
    uint8_t data[TAILRTC_SLAB_SLOT_SIZE];
} tailrtc_rtp_hist_entry_t;

struct tailrtc_s {
    tailrtc_config_t config;

    tailrtc_sock_t sock;
    int is_dual_stack;
    uint16_t local_port;
#if defined(_WIN32)
    tailrtc_sock_t wake_sock;
#else
    int wake_pipe[2];
#endif
    _Atomic int tailscale_only;

    char local_ufrag[16];
    char local_pwd[32];
    char preferred_codec[16];
    int prefer_h265_main10;
    uint64_t ice_tie_breaker;
    uint32_t video_ssrc;
    uint32_t rtx_ssrc;
    uint32_t audio_ssrc;
    uint32_t sdp_version;

    tailrtc_stun_tx_t stun_txs[TAILRTC_STUN_TX_RING];
    size_t stun_tx_count;
    size_t stun_tx_next;

    tailrtc_sdp_offer_t offer;
    int has_offer;
    int local_is_dtls_server;

    struct sockaddr_storage remote_candidates[TAILRTC_MAX_CANDIDATES];
    socklen_t remote_candidate_lens[TAILRTC_MAX_CANDIDATES];
    size_t remote_candidate_count;
    struct sockaddr_storage remote_addr;
    socklen_t remote_addr_len;
    int has_remote_addr;
    int remote_nominated;
    tailrtc_pending_peer_t pending_peers[TAILRTC_MAX_PENDING_PEERS];
    size_t pending_peer_count;
    int dtls_rx_seen;
    uint64_t last_consent_ms;

    tailrtc_dtls_t *dtls;
    tailrtc_sctp_t *sctp;
    _Atomic uint32_t peer_max_dc_msg_size;
    _Atomic(tailrtc_srtp_t *) srtp;

    tailrtc_rtp_sender_t rtp_sender;
    tailrtc_rtp_sender_t audio_rtp_sender;
    tailrtc_rtcp_fir_state_t fir_state;
    tailrtc_mutex_t send_lock;
    tailrtc_slab_t tx_slab;

    /* Priority audio ring (zero malloc, bypasses video pacer) */
    tailrtc_mutex_t audio_lock;
    tailrtc_audio_slot_t audio_ring[TAILRTC_AUDIO_RING_SLOTS];
    _Atomic uint32_t audio_head;
    _Atomic uint32_t audio_tail;
    _Atomic int video_enabled;
    _Atomic int audio_enabled;
    _Atomic uint8_t audio_pt;
    _Atomic int audio_stereo;

    /* I/O-thread-only TX/RTX/BWE/Pacer state (zero lock contention on hot path) */
    uint16_t rtx_seq;
    uint16_t twcc_seq;
    int has_protected_slot;
    uint32_t protected_slot_idx;
    uint16_t protected_slot_twcc_seq;
    int protected_slot_has_twcc;
    double pacer_tokens_bytes;
    uint64_t pacer_last_us;
    uint64_t pacer_next_wait_us;
    double io_rtt_ms;
    int tx_mid_frame;
    uint32_t tx_mid_frame_ts;
    uint64_t socket_stall_since_ms;
    uint64_t last_impairment_us;
    int playout_elevated;
    tailrtc_bwe_t bwe;
    tailrtc_rtp_hist_entry_t rtp_history[TAILRTC_HISTORY_SLOTS];

    /* Atomic bitrate limit updates from API thread -> I/O thread */
    _Atomic uint32_t desired_min_bps;
    _Atomic uint32_t desired_max_bps;
    _Atomic int limits_dirty;

#if defined(_WIN32)
    HANDLE io_thread;
    DWORD io_thread_id;
#else
    pthread_t io_thread;
#endif
    int io_thread_started;
    _Atomic int stop_flag;
    _Atomic int destroy_deferred;

    _Atomic int connected;
    _Atomic int ice_connected;
    _Atomic int dtls_connected;
    _Atomic int dtls_failed;
    _Atomic int disconnected_notified;
    _Atomic uint64_t last_kf_req_ms;
    _Atomic int slab_kf_pending;
    _Atomic int slab_oversized_stepdown;

    tailrtc_mutex_t stats_lock;
    uint64_t packets_sent;
    uint64_t bytes_sent;
    uint64_t frames_sent;
    uint64_t keyframes_sent;
    uint64_t pli_count;
    uint64_t fir_count;
    uint64_t nack_count;
    uint64_t retransmitted_packets_sent;
    uint64_t retransmitted_bytes_sent;
    uint64_t rtcp_sr_sent;
    uint64_t rtcp_rr_received;
    uint64_t audio_packets_sent;
    uint64_t audio_bytes_sent;
    double rtt_ms;
    uint32_t available_outgoing_bitrate_bps;
    uint32_t target_bitrate_bps;
    tailrtc_video_codec_t negotiated_codec;
    uint8_t negotiated_video_pt;
    uint8_t negotiated_rtx_pt;
    uint8_t negotiated_twcc_ext_id;
    char negotiated_profile_level_id[16];
    char negotiated_fmtp[128];
    int negotiated_h265_profile_id;
};

/* Crypto helpers (tailrtc_crypto.c) */
int tailrtc_random_bytes(uint8_t *out, size_t len);
void tailrtc_zeroize(void *buf, size_t len);
int tailrtc_hmac_sha1(const uint8_t *key, size_t key_len,
                      const uint8_t *data, size_t data_len,
                      uint8_t out[20]);
int tailrtc_hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t out[32]);
/* Core session resources (tailrtc.c) */
void tailrtc_free_resources(tailrtc_t *rtc);

/* Transport & I/O loop (tailrtc_transport.c) */
int tailrtc_is_tailscale_sockaddr(const struct sockaddr_storage *ss);
int tailrtc_normalize_peer_addr(const tailrtc_t *rtc,
                                const struct sockaddr_storage *in,
                                struct sockaddr_storage *out,
                                socklen_t *out_len);
void tailrtc_wake_io_thread(tailrtc_t *rtc);
int tailrtc_dtls_udp_send_cb(void *ctx, const uint8_t *buf, size_t len);
int tailrtc_sctp_dtls_send_cb(void *ctx, const uint8_t *buf, size_t len);
void tailrtc_sctp_dc_open_cb(void *ctx, uint16_t stream_id, const char *label);
void tailrtc_sctp_dc_msg_cb(void *ctx, uint16_t stream_id, uint32_t ppid,
                            const uint8_t *data, size_t len);
void tailrtc_fire_target_bitrate(tailrtc_t *rtc, uint32_t bitrate_bps);
int tailrtc_fire_request_keyframe(tailrtc_t *rtc);
uint32_t tailrtc_video_frame_packet_count(const tailrtc_rtp_sender_t *sender,
                                          const tailrtc_video_frame_t *frame);
int tailrtc_transport_start_io(tailrtc_t *rtc);

/* Media TX/RX, pacer, NACK/RTX, RTCP (tailrtc_media.c) */
int tailrtc_maybe_send_rtcp_sr(tailrtc_t *rtc);
void tailrtc_update_playout_delay(tailrtc_t *rtc, double rtt_ms);
void tailrtc_handle_rtcp_packet(tailrtc_t *rtc, uint8_t *rx_buf, size_t len);
void tailrtc_drain_audio_ring(tailrtc_t *rtc);
int tailrtc_drain_tx_slab(tailrtc_t *rtc);

/* ---- Utility ---- */
uint64_t tailrtc_now_ms(void);
uint64_t tailrtc_now_us(void);
uint64_t tailrtc_now_unix_us(void);

#endif /* TAILRTC_INTERNAL_H */
