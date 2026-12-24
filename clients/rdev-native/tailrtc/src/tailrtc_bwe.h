#ifndef TAILRTC_BWE_H
#define TAILRTC_BWE_H

#include <stddef.h>
#include <stdint.h>

/* ---- Pure C11 TWCC + Trendline Delay-Based GCC BWE ---- */
#define TAILRTC_BWE_PKT_RING 4096u
#define TAILRTC_BWE_PKT_MASK (TAILRTC_BWE_PKT_RING - 1u)
#define TAILRTC_BWE_FB_WIN   16384u
#define TAILRTC_BWE_FB_MASK  (TAILRTC_BWE_FB_WIN - 1u)
#define TAILRTC_BWE_TREND_WINDOW 20u
#define TAILRTC_BWE_ACK_WINDOW 64u

typedef enum {
    TAILRTC_BW_NORMAL = 0,
    TAILRTC_BW_UNDERUSE = 1,
    TAILRTC_BW_OVERUSE = 2
} tailrtc_bw_usage_t;

typedef struct tailrtc_bwe_sent_pkt_s {
    uint16_t twcc_seq;
    uint16_t size_bytes;
    uint8_t valid;
    uint8_t reported;
    int64_t send_time_us;
} tailrtc_bwe_sent_pkt_t;

typedef struct tailrtc_bwe_burst_s {
    int valid;
    int64_t first_send_us;
    int64_t last_send_us;
    int64_t first_recv_us;
    int64_t last_recv_us;
} tailrtc_bwe_burst_t;

typedef struct tailrtc_bwe_trend_pt_s {
    double arrival_ms;
    double smoothed_delay_ms;
} tailrtc_bwe_trend_pt_t;

typedef struct tailrtc_bwe_ack_sample_s {
    int64_t time_us;
    uint32_t bytes;
} tailrtc_bwe_ack_sample_t;

typedef struct tailrtc_bwe_s {
    uint32_t min_bps;
    uint32_t max_bps;
    uint32_t delay_target_bps;
    uint32_t loss_target_bps;
    uint32_t target_bps;
    uint32_t last_notified_bps;
    int64_t last_notify_us;

    tailrtc_bwe_sent_pkt_t sent_ring[TAILRTC_BWE_PKT_RING];
    uint64_t fb_reported[TAILRTC_BWE_FB_WIN / 64u];
    uint16_t last_sent_seq;
    uint8_t has_sent_seq;

    /* Reference time unwrapping for 24-bit TWCC ref_time (64 ms units) */
    int has_ref_time;
    int32_t last_ref_time_24;
    int64_t ref_time_base_us;

    /* 5 ms send-burst inter-arrival state */
    tailrtc_bwe_burst_t prev_burst;
    tailrtc_bwe_burst_t cur_burst;

    /* Trendline delay estimator */
    double accumulated_delay_ms;
    double smoothed_delay_ms;
    double first_arrival_ms;
    int has_first_arrival;
    double last_trend_arrival_ms;
    double prev_modified_trend;
    double threshold_ms;
    double overuse_time_ms;
    int overuse_counter;
    uint32_t num_deltas;
    tailrtc_bwe_trend_pt_t trend_hist[TAILRTC_BWE_TREND_WINDOW];
    size_t trend_count;
    size_t trend_head;
    tailrtc_bw_usage_t bw_state;

    /* AIMD rate controller */
    int rate_state; /* 0 = INCREASE, 1 = HOLD, 2 = DECREASE */
    int64_t last_rate_update_us;
    int64_t last_overuse_us;
    int64_t last_decrease_us;
    int64_t fb_max_send_us;
    int has_fb_max_send;
    int had_overuse;
    int was_idle_alr;
    int64_t idle_exit_us;
    int64_t burst_ramp_until_us;

    /* Acknowledged bitrate estimator (350 ms sliding window + 120 ms fast window) */
    tailrtc_bwe_ack_sample_t ack_ring[TAILRTC_BWE_ACK_WINDOW];
    size_t ack_head;
    size_t ack_count;
    double acked_bps;
    double fast_acked_bps;

    /* Relative one-way queuing delay tracker (2-bucket windowed min-OWD) */
    int has_owd;
    int64_t owd_win_cur_us;
    int64_t owd_win_prev_us;
    int64_t owd_win_start_us;
    int64_t owd_anchor_us;
    int64_t last_owd_change_us;
    int64_t qdelay_high_since_us;
    double qdelay_ms;

    /* Sent bitrate estimator (350 ms sliding window, 20 ms buckets) */
    tailrtc_bwe_ack_sample_t sent_rate_ring[TAILRTC_BWE_ACK_WINDOW];
    size_t sent_rate_head;
    size_t sent_rate_count;
    int64_t sent_bucket_start_us;
    double sent_bps;

    /* Loss-based controller */
    uint32_t loss_win_recv;
    uint32_t loss_win_lost;
    int64_t loss_win_start_us;
    int64_t last_loss_decrease_us;
    double last_loss_rate;

    /* Propagation RTT tracking (2-bucket windowed min-RTT in ms; 0 if unmeasured) */
    double rtt_ms;
    double min_rtt_ms;
    double rtt_win_cur_ms;
    double rtt_win_prev_ms;
    int64_t rtt_win_start_us;
} tailrtc_bwe_t;

void tailrtc_bwe_init(tailrtc_bwe_t *bwe, uint32_t min_bps, uint32_t max_bps);
void tailrtc_bwe_set_limits(tailrtc_bwe_t *bwe, uint32_t min_bps, uint32_t max_bps);
void tailrtc_bwe_on_rtt(tailrtc_bwe_t *bwe, double rtt_ms, int64_t now_us);
int tailrtc_bwe_on_initial_rtt(tailrtc_bwe_t *bwe, double rtt_ms, uint32_t *out_new_target_bps);
void tailrtc_bwe_on_packet_sent(tailrtc_bwe_t *bwe,
                                uint16_t twcc_seq,
                                int64_t send_time_us,
                                uint16_t size_bytes,
                                int is_rtx);

/* Processes an RTCP TWCC feedback packet (PT=205, FMT=15).
 * Returns 1 if target bitrate should be notified to encoder, 0 otherwise, <0 on malformed packet. */
int tailrtc_bwe_on_twcc_feedback(tailrtc_bwe_t *bwe,
                                 const uint8_t *pkt,
                                 size_t len,
                                 int64_t now_us,
                                 uint32_t *out_new_target_bps);

#endif /* TAILRTC_BWE_H */
