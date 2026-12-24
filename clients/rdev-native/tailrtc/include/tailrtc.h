#ifndef TAILRTC_H
#define TAILRTC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tailrtc_s tailrtc_t;

typedef enum {
    TAILRTC_CODEC_H264 = 0,
    TAILRTC_CODEC_H265 = 1
} tailrtc_video_codec_t;

typedef struct tailrtc_config_s {
    void *user_data;
    void (*on_connected)(void *user_data);
    void (*on_disconnected)(void *user_data);
    void (*on_request_keyframe)(void *user_data);
    void (*on_target_bitrate)(void *user_data, uint32_t bitrate_bps);
    void (*on_datachannel_open)(void *user_data, const char *label);
    void (*on_datachannel_message)(void *user_data, const uint8_t *data, size_t len);
    uint32_t max_bitrate_bps;
    uint32_t min_bitrate_bps;
    uint16_t mtu;
    int tailscale_only; /* 0 = allow any peer (direct/loopback), 1 = Tailscale CGNAT/ULA only */
} tailrtc_config_t;

typedef struct tailrtc_video_frame_s {
    tailrtc_video_codec_t codec;
    const uint8_t *data;
    size_t len;
    int is_avcc; /* 1 = 4-byte BE length-prefixed (AVCC/HVCC), 0 = Annex B */
    uint32_t rtp_timestamp_90khz;
    int is_keyframe;
    const uint8_t *vps;
    size_t vps_len;
    const uint8_t *sps;
    size_t sps_len;
    const uint8_t *pps;
    size_t pps_len;
} tailrtc_video_frame_t;

typedef struct tailrtc_stats_s {
    int connected;
    int ice_connected;
    int dtls_connected;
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
    uint64_t slab_drops;
    uint64_t audio_packets_sent;
    uint64_t audio_bytes_sent;
    double rtt_ms;
    uint32_t available_outgoing_bitrate_bps;
    uint32_t target_bitrate_bps;
    tailrtc_video_codec_t negotiated_codec;
    uint8_t negotiated_video_pt;
    uint8_t negotiated_rtx_pt;
    uint8_t negotiated_twcc_ext_id;
    uint8_t negotiated_audio_pt;
    int audio_enabled;
    int audio_stereo;
    int sctp_connected;
    int datachannel_open;
    char negotiated_profile_level_id[16];
    char negotiated_fmtp[128];
    int negotiated_h265_profile_id;
} tailrtc_stats_t;

/*
 * Creates a TailRTC session: binds a non-blocking ephemeral UDP socket,
 * generates an ephemeral self-signed ECDSA P-256 DTLS certificate + SHA-256
 * fingerprint, and initializes pre-allocated 1500-byte packet slabs.
 */
tailrtc_t *tailrtc_create(const tailrtc_config_t *config);

/*
 * Stops the background I/O thread, closes the socket, and frees all resources.
 * Safe to call with NULL.
 */
void tailrtc_destroy(tailrtc_t *rtc);

/*
 * Sets the preferred video codec ("H265", "HEVC", "H264", or NULL for default H264)
 * before calling tailrtc_handle_offer().
 */
void tailrtc_set_preferred_codec(tailrtc_t *rtc, const char *codec);

/*
 * Enables (1) or disables (0) HEVC Main10 (profile-id=2) preference during SDP
 * negotiation before calling tailrtc_handle_offer().
 */
void tailrtc_set_prefer_h265_main10(tailrtc_t *rtc, int enabled);

/*
 * Enables (1) or disables (0) strict Tailscale-only ICE/UDP enforcement
 * (100.64.0.0/10 and fd7a:115c:a1e0::/48) before calling tailrtc_handle_offer().
 */
void tailrtc_set_tailscale_only(tailrtc_t *rtc, int enabled);

/*
 * Updates BWE bitrate bounds (thread-safe). Pass 0 for min_bps to keep default (300 kbps).
 */
void tailrtc_set_bitrate_limits(tailrtc_t *rtc, uint32_t min_bps, uint32_t max_bps);

/*
 * Parses an SDP Offer, starts the dedicated ICE/DTLS/SRTP/RTCP I/O thread,
 * and writes an RFC 4566/8843 SDP Answer into answer_buf.
 * Returns 0 on success, negative error code on failure.
 */
int tailrtc_handle_offer(tailrtc_t *rtc,
                         const char *offer_sdp,
                         const char *const *host_ips,
                         size_t host_ip_count,
                         char *answer_buf,
                         size_t answer_cap);

/*
 * Renegotiates an updated SDP Offer on an existing session (e.g., late audio enable)
 * without resetting ICE, DTLS, SRTP, SCTP, or video state.
 * Returns 0 on success, negative error code on failure.
 */
int tailrtc_renegotiate_offer(tailrtc_t *rtc,
                              const char *offer_sdp,
                              const char *const *host_ips,
                              size_t host_ip_count,
                              char *answer_buf,
                              size_t answer_cap);

/*
 * Enqueues a UTF-8 DataChannel message (up to 262,144 bytes) for reliable ordered
 * SCTP-over-DTLS delivery on the I/O thread. Thread-safe.
 * Returns 0 on success, negative on error or if DataChannel is not open.
 */
int tailrtc_send_datachannel(tailrtc_t *rtc, const char *utf8, size_t len);
int tailrtc_send_datachannel_binary(tailrtc_t *rtc, const uint8_t *data, size_t len);

#define TAILRTC_AUDIO_MAX_PAYLOAD 1200u

/*
 * Enqueues an encoded Opus audio packet into the priority audio ring (zero malloc,
 * bypasses video pacer) for immediate SRTP transmission on the I/O thread. Thread-safe.
 * Returns 0 on success, negative on error.
 */
int tailrtc_send_audio_packet(tailrtc_t *rtc,
                              const uint8_t *opus_data,
                              size_t len,
                              uint32_t rtp_ts_48khz);

/*
 * Packetizes an H.264 or H.265 video frame directly into the pre-allocated
 * slab ring buffer with zero malloc on the hot path.
 * Returns number of RTP packets enqueued (>= 0), or negative on error.
 */
int tailrtc_send_video_frame_ex(tailrtc_t *rtc, const tailrtc_video_frame_t *frame);

/*
 * Copies current transport statistics into *out. Thread-safe.
 */
void tailrtc_get_stats(tailrtc_t *rtc, tailrtc_stats_t *out);

/*
 * Returns the bound local UDP port (host byte order), or 0 if invalid.
 */
uint16_t tailrtc_local_port(const tailrtc_t *rtc);

#ifdef __cplusplus
}
#endif

#endif /* TAILRTC_H */
