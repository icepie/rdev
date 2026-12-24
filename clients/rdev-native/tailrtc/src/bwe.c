#include "tailrtc_internal.h"

#include <math.h>
#include <string.h>

#define BWE_DEFAULT_MIN_BPS 300000u
#define BWE_DEFAULT_MAX_BPS 25000000u
#define BWE_BURST_GROUP_US     5000LL
#define BWE_BURST_MAX_RECV_US  35000LL
#define BWE_TREND_GAIN         4.0
#define BWE_TREND_SMOOTH       0.9
#define BWE_K_UP               0.0087
#define BWE_K_DOWN             0.00018
#define BWE_MIN_THRESH_MS      6.0
#define BWE_MAX_THRESH_MS      600.0
#define BWE_MAX_THRESH_DT_MS   100.0
#define BWE_OVERUSE_TIME_MS    85.0
#define BWE_ACK_WINDOW_US      350000LL
#define BWE_FAST_ACK_WINDOW_US 120000LL
#define BWE_SENT_BUCKET_US     20000LL
#define BWE_OWD_WIN_US         10000000LL

static uint32_t clamp_u32(double v, uint32_t lo, uint32_t hi)
{
    if (v < (double)lo) return lo;
    if (v > (double)hi) return hi;
    return (uint32_t)v;
}

void tailrtc_bwe_init(tailrtc_bwe_t *bwe, uint32_t min_bps, uint32_t max_bps)
{
    if (!bwe) return;
    memset(bwe, 0, sizeof(*bwe));
    bwe->min_bps = min_bps > 0 ? min_bps : BWE_DEFAULT_MIN_BPS;
    bwe->max_bps = max_bps > 0 ? max_bps : BWE_DEFAULT_MAX_BPS;
    if (bwe->max_bps < bwe->min_bps) bwe->max_bps = bwe->min_bps;

    uint32_t start_bps = clamp_u32(4000000.0, bwe->min_bps, bwe->max_bps);
    bwe->delay_target_bps = start_bps;
    bwe->loss_target_bps = bwe->max_bps;
    bwe->target_bps = start_bps;
    bwe->last_notified_bps = start_bps;
    bwe->threshold_ms = 12.5;
    bwe->bw_state = TAILRTC_BW_NORMAL;
    bwe->rate_state = 0; /* INCREASE */
}

void tailrtc_bwe_set_limits(tailrtc_bwe_t *bwe, uint32_t min_bps, uint32_t max_bps)
{
    if (!bwe) return;
    if (min_bps > 0) bwe->min_bps = min_bps;
    if (max_bps > 0) bwe->max_bps = max_bps;
    if (bwe->max_bps < bwe->min_bps) bwe->max_bps = bwe->min_bps;
    bwe->delay_target_bps = clamp_u32((double)bwe->delay_target_bps, bwe->min_bps, bwe->max_bps);
    bwe->loss_target_bps = clamp_u32((double)bwe->loss_target_bps, bwe->min_bps, bwe->max_bps);
    uint32_t combined = bwe->delay_target_bps < bwe->loss_target_bps
        ? bwe->delay_target_bps : bwe->loss_target_bps;
    bwe->target_bps = clamp_u32((double)combined, bwe->min_bps, bwe->max_bps);
}

void tailrtc_bwe_on_rtt(tailrtc_bwe_t *bwe, double rtt_ms, int64_t now_us)
{
    if (!bwe || !isfinite(rtt_ms) || rtt_ms <= 0.0) return;
    bwe->rtt_ms = rtt_ms;
    if (bwe->rtt_win_cur_ms <= 0.0) {
        bwe->rtt_win_cur_ms = rtt_ms;
        bwe->rtt_win_prev_ms = rtt_ms;
        bwe->rtt_win_start_us = now_us;
    } else if (now_us > 0 && bwe->rtt_win_start_us == 0) {
        bwe->rtt_win_start_us = now_us;
        if (rtt_ms < bwe->rtt_win_cur_ms) bwe->rtt_win_cur_ms = rtt_ms;
    } else if (now_us > bwe->rtt_win_start_us &&
               (now_us - bwe->rtt_win_start_us) >= 5000000LL) {
        if ((now_us - bwe->rtt_win_start_us) >= 10000000LL) {
            bwe->rtt_win_prev_ms = rtt_ms;
        } else {
            bwe->rtt_win_prev_ms = bwe->rtt_win_cur_ms;
        }
        bwe->rtt_win_cur_ms = rtt_ms;
        bwe->rtt_win_start_us = now_us;
    } else if (rtt_ms < bwe->rtt_win_cur_ms) {
        bwe->rtt_win_cur_ms = rtt_ms;
    }
    bwe->min_rtt_ms = (bwe->rtt_win_prev_ms > 0.0 && bwe->rtt_win_prev_ms < bwe->rtt_win_cur_ms)
        ? bwe->rtt_win_prev_ms : bwe->rtt_win_cur_ms;
}

int tailrtc_bwe_on_initial_rtt(tailrtc_bwe_t *bwe, double rtt_ms, uint32_t *out_new_target_bps)
{
    if (!bwe || !isfinite(rtt_ms) || rtt_ms <= 0.0) return 0;
    tailrtc_bwe_on_rtt(bwe, rtt_ms, bwe->last_rate_update_us);
    if (rtt_ms >= 20.0) return 0;
    if (bwe->had_overuse || bwe->num_deltas != 0) return 0;
    double start_bps;
    if (rtt_ms < 15.0) {
        start_bps = (bwe->max_bps >= 30000000u) ? 18000000.0 : 12000000.0;
    } else {
        start_bps = 10000000.0;
    }
    uint32_t init_start = clamp_u32(start_bps, bwe->min_bps, bwe->max_bps);
    if (init_start <= bwe->delay_target_bps) return 0;
    bwe->delay_target_bps = init_start;
    uint32_t combined = bwe->delay_target_bps < bwe->loss_target_bps
        ? bwe->delay_target_bps : bwe->loss_target_bps;
    bwe->target_bps = clamp_u32((double)combined, bwe->min_bps, bwe->max_bps);
    bwe->last_notified_bps = bwe->target_bps;
    if (out_new_target_bps) *out_new_target_bps = bwe->target_bps;
    return 1;
}

static void rate_window_estimate(const tailrtc_bwe_ack_sample_t *ring,
                                 size_t count,
                                 int64_t now_us,
                                 int64_t window_us,
                                 int use_ema,
                                 double *io_bps)
{
    int64_t win_start_us = now_us;
    int64_t fallback_start_us = 0;
    int has_fallback = 0;
    for (size_t i = 0; i < count; i++) {
        int64_t t = ring[i].time_us;
        if (now_us > t) {
            int64_t age = now_us - t;
            if (age <= window_us) {
                if (t < win_start_us) win_start_us = t;
            } else if (age <= 1000000LL) {
                if (!has_fallback || t > fallback_start_us) {
                    fallback_start_us = t;
                    has_fallback = 1;
                }
            }
        }
    }
    if (win_start_us == now_us && has_fallback) win_start_us = fallback_start_us;
    if (now_us <= win_start_us) return;

    int64_t span_us = now_us - win_start_us;
    if (span_us < 40000LL) return;

    uint64_t sum_bytes = 0;
    for (size_t i = 0; i < count; i++) {
        int64_t t = ring[i].time_us;
        if (t > win_start_us && t <= now_us) sum_bytes += ring[i].bytes;
    }
    if (sum_bytes > 0u) {
        double inst_bps = ((double)sum_bytes * 8.0 * 1e6) / (double)span_us;
        if (!use_ema || *io_bps <= 0.0) {
            *io_bps = inst_bps;
        } else {
            double alpha = (inst_bps < *io_bps) ? 0.55 : 0.35;
            *io_bps = (1.0 - alpha) * (*io_bps) + alpha * inst_bps;
        }
    }
}

static void sent_estimator_update(tailrtc_bwe_t *bwe, int64_t send_time_us, uint32_t sent_bytes)
{
    if (sent_bytes == 0u) return;
    if (bwe->sent_rate_count > 0u &&
        send_time_us >= bwe->sent_bucket_start_us &&
        (send_time_us - bwe->sent_bucket_start_us) < BWE_SENT_BUCKET_US) {
        size_t last = (bwe->sent_rate_head + TAILRTC_BWE_ACK_WINDOW - 1u) % TAILRTC_BWE_ACK_WINDOW;
        bwe->sent_rate_ring[last].bytes += sent_bytes;
        bwe->sent_rate_ring[last].time_us = send_time_us;
        return;
    }
    bwe->sent_rate_ring[bwe->sent_rate_head].time_us = send_time_us;
    bwe->sent_rate_ring[bwe->sent_rate_head].bytes = sent_bytes;
    bwe->sent_rate_head = (bwe->sent_rate_head + 1u) % TAILRTC_BWE_ACK_WINDOW;
    if (bwe->sent_rate_count < TAILRTC_BWE_ACK_WINDOW) bwe->sent_rate_count++;
    bwe->sent_bucket_start_us = send_time_us;
    rate_window_estimate(bwe->sent_rate_ring, bwe->sent_rate_count, send_time_us,
                         BWE_ACK_WINDOW_US, 1, &bwe->sent_bps);
}

static int bwe_is_idle_alr(const tailrtc_bwe_t *bwe)
{
    return (bwe->sent_bps > 0.0 && bwe->sent_bps < 500000.0 &&
            bwe->sent_bps < 0.5 * (double)bwe->delay_target_bps &&
            bwe->sent_bps < 0.5 * (double)bwe->target_bps);
}

static int bwe_is_semi_idle_healthy(const tailrtc_bwe_t *bwe)
{
    return (bwe->sent_bps > 0.0 &&
            bwe->sent_bps < 2500000.0 &&
            bwe->sent_bps < 0.20 * (double)bwe->delay_target_bps &&
            bwe->acked_bps >= 0.50 * bwe->sent_bps &&
            bwe->last_loss_rate < 0.02);
}

static int fb_bitmap_test(const tailrtc_bwe_t *bwe, uint16_t seq)
{
    uint16_t idx = (uint16_t)(seq & TAILRTC_BWE_FB_MASK);
    return (bwe->fb_reported[idx >> 6] & (1ULL << (idx & 63u))) != 0u;
}

static void fb_bitmap_set(tailrtc_bwe_t *bwe, uint16_t seq)
{
    uint16_t idx = (uint16_t)(seq & TAILRTC_BWE_FB_MASK);
    bwe->fb_reported[idx >> 6] |= (1ULL << (idx & 63u));
}

static void fb_bitmap_clear(tailrtc_bwe_t *bwe, uint16_t seq)
{
    uint16_t idx = (uint16_t)(seq & TAILRTC_BWE_FB_MASK);
    bwe->fb_reported[idx >> 6] &= ~(1ULL << (idx & 63u));
}

void tailrtc_bwe_on_packet_sent(tailrtc_bwe_t *bwe,
                                uint16_t twcc_seq,
                                int64_t send_time_us,
                                uint16_t size_bytes,
                                int is_rtx)
{
    (void)is_rtx;
    if (!bwe) {
        return;
    }
    tailrtc_bwe_sent_pkt_t *slot = &bwe->sent_ring[twcc_seq & TAILRTC_BWE_PKT_MASK];
    slot->twcc_seq = twcc_seq;
    slot->size_bytes = size_bytes;
    slot->valid = 1u;
    slot->reported = 0u;
    slot->send_time_us = send_time_us;
    fb_bitmap_clear(bwe, twcc_seq);
    if (!bwe->has_sent_seq || (int16_t)(twcc_seq - bwe->last_sent_seq) > 0) {
        bwe->has_sent_seq = 1;
        bwe->last_sent_seq = twcc_seq;
    }
    sent_estimator_update(bwe, send_time_us, (uint32_t)size_bytes);
}

static double trendline_linear_fit(const tailrtc_bwe_t *bwe)
{
    if (bwe->trend_count < 2u) {
        return 0.0;
    }
    double sum_x = 0.0;
    double sum_y = 0.0;
    for (size_t i = 0; i < bwe->trend_count; i++) {
        sum_x += bwe->trend_hist[i].arrival_ms;
        sum_y += bwe->trend_hist[i].smoothed_delay_ms;
    }
    double x_avg = sum_x / (double)bwe->trend_count;
    double y_avg = sum_y / (double)bwe->trend_count;
    double num = 0.0;
    double den = 0.0;
    for (size_t i = 0; i < bwe->trend_count; i++) {
        double dx = bwe->trend_hist[i].arrival_ms - x_avg;
        double dy = bwe->trend_hist[i].smoothed_delay_ms - y_avg;
        num += dx * dy;
        den += dx * dx;
    }
    if (den <= 1e-9) {
        return 0.0;
    }
    return num / den;
}

static void trendline_update(tailrtc_bwe_t *bwe, double recv_time_ms, double delay_delta_ms)
{
    if (!bwe->has_first_arrival) {
        bwe->has_first_arrival = 1;
        bwe->first_arrival_ms = recv_time_ms;
        bwe->last_trend_arrival_ms = recv_time_ms;
    }

    double delta_t_ms = recv_time_ms - bwe->last_trend_arrival_ms;
    if (delta_t_ms < 0.0) {
        delta_t_ms = 0.0;
    }
    if (delta_t_ms > 500.0) {
        delta_t_ms = 500.0;
    }
    bwe->last_trend_arrival_ms = recv_time_ms;

    bwe->num_deltas++;
    if (bwe->num_deltas > 1000u) {
        bwe->num_deltas = 1000u;
    }

    bwe->accumulated_delay_ms += delay_delta_ms;
    bwe->smoothed_delay_ms = BWE_TREND_SMOOTH * bwe->smoothed_delay_ms +
                             (1.0 - BWE_TREND_SMOOTH) * bwe->accumulated_delay_ms;

    double rel_arrival_ms = recv_time_ms - bwe->first_arrival_ms;
    bwe->trend_hist[bwe->trend_head].arrival_ms = rel_arrival_ms;
    bwe->trend_hist[bwe->trend_head].smoothed_delay_ms = bwe->smoothed_delay_ms;
    bwe->trend_head = (bwe->trend_head + 1u) % TAILRTC_BWE_TREND_WINDOW;
    if (bwe->trend_count < TAILRTC_BWE_TREND_WINDOW) {
        bwe->trend_count++;
    }

    double trend = 0.0;
    if (bwe->trend_count >= 5u) {
        trend = trendline_linear_fit(bwe);
    }

    double min_deltas = bwe->num_deltas < 60u ? (double)bwe->num_deltas : 60.0;
    double modified_trend = min_deltas * trend * BWE_TREND_GAIN;

    if (modified_trend > bwe->threshold_ms) {
        if (bwe->overuse_time_ms < 0.0) {
            bwe->overuse_time_ms = delta_t_ms * 0.5;
        } else {
            bwe->overuse_time_ms += delta_t_ms;
        }
        bwe->overuse_counter++;
        if (bwe->overuse_time_ms > BWE_OVERUSE_TIME_MS &&
            bwe->overuse_counter > 1 &&
            modified_trend >= bwe->prev_modified_trend) {
            bwe->overuse_time_ms = 0.0;
            bwe->overuse_counter = 0;
            bwe->bw_state = TAILRTC_BW_OVERUSE;
        }
    } else if (modified_trend < -bwe->threshold_ms) {
        bwe->overuse_time_ms = -1.0;
        bwe->overuse_counter = 0;
        bwe->bw_state = TAILRTC_BW_UNDERUSE;
    } else {
        bwe->overuse_time_ms = -1.0;
        bwe->overuse_counter = 0;
        bwe->bw_state = TAILRTC_BW_NORMAL;
    }

    double abs_trend = fabs(modified_trend);
    if (abs_trend <= bwe->threshold_ms + 15.0) {
        double thresh_dt_ms = (delta_t_ms > BWE_MAX_THRESH_DT_MS) ? BWE_MAX_THRESH_DT_MS : delta_t_ms;
        if (abs_trend < bwe->threshold_ms) {
            bwe->threshold_ms -= BWE_K_DOWN * bwe->threshold_ms * thresh_dt_ms;
        } else {
            bwe->threshold_ms += BWE_K_UP * (abs_trend - bwe->threshold_ms) * thresh_dt_ms;
        }
        if (bwe->threshold_ms < BWE_MIN_THRESH_MS) bwe->threshold_ms = BWE_MIN_THRESH_MS;
        if (bwe->threshold_ms > BWE_MAX_THRESH_MS) bwe->threshold_ms = BWE_MAX_THRESH_MS;
    }

    bwe->prev_modified_trend = modified_trend;
}

static void burst_add_packet(tailrtc_bwe_t *bwe, int64_t send_us, int64_t recv_us)
{
    if (!bwe->cur_burst.valid) {
        bwe->cur_burst.valid = 1;
        bwe->cur_burst.first_send_us = send_us;
        bwe->cur_burst.last_send_us = send_us;
        bwe->cur_burst.first_recv_us = recv_us;
        bwe->cur_burst.last_recv_us = recv_us;
        return;
    }

    if (send_us < bwe->cur_burst.first_send_us) {
        /* Reordered send timestamp; ignore for burst grouping */
        return;
    }

    if (send_us - bwe->cur_burst.first_send_us <= BWE_BURST_GROUP_US &&
        recv_us - bwe->cur_burst.first_recv_us <= BWE_BURST_MAX_RECV_US) {
        if (send_us >= bwe->cur_burst.last_send_us) {
            bwe->cur_burst.last_send_us = send_us;
            bwe->cur_burst.last_recv_us = recv_us;
        }
        return;
    }

    /* Complete current burst and compute inter-arrival delta against previous burst */
    if (bwe->prev_burst.valid) {
        double send_delta_ms = (double)(bwe->cur_burst.last_send_us - bwe->prev_burst.last_send_us) / 1000.0;
        double recv_delta_ms = (double)(bwe->cur_burst.last_recv_us - bwe->prev_burst.last_recv_us) / 1000.0;
        if (send_delta_ms >= 0.0 && send_delta_ms < 1000.0 &&
            (send_delta_ms > 0.0 || recv_delta_ms > 5.0) &&
            recv_delta_ms > -1000.0 && recv_delta_ms < 2000.0) {
            double delay_delta_ms = recv_delta_ms - send_delta_ms;
            double recv_time_ms = (double)bwe->cur_burst.last_recv_us / 1000.0;
            trendline_update(bwe, recv_time_ms, delay_delta_ms);
        }
    }

    bwe->prev_burst = bwe->cur_burst;
    bwe->cur_burst.valid = 1;
    bwe->cur_burst.first_send_us = send_us;
    bwe->cur_burst.last_send_us = send_us;
    bwe->cur_burst.first_recv_us = recv_us;
    bwe->cur_burst.last_recv_us = recv_us;
}

static void ack_estimator_update(tailrtc_bwe_t *bwe, int64_t now_us, uint32_t acked_bytes)
{
    if (acked_bytes == 0u) return;
    bwe->ack_ring[bwe->ack_head].time_us = now_us;
    bwe->ack_ring[bwe->ack_head].bytes = acked_bytes;
    bwe->ack_head = (bwe->ack_head + 1u) % TAILRTC_BWE_ACK_WINDOW;
    if (bwe->ack_count < TAILRTC_BWE_ACK_WINDOW) bwe->ack_count++;
    rate_window_estimate(bwe->ack_ring, bwe->ack_count, now_us,
                         BWE_ACK_WINDOW_US, 1, &bwe->acked_bps);
    rate_window_estimate(bwe->ack_ring, bwe->ack_count, now_us,
                         BWE_FAST_ACK_WINDOW_US, 0, &bwe->fast_acked_bps);
}

static void owd_update(tailrtc_bwe_t *bwe, int64_t now_us, int64_t fb_min_owd_us)
{
    if (!bwe->has_owd) {
        bwe->has_owd = 1;
        bwe->owd_win_cur_us = bwe->owd_win_prev_us = fb_min_owd_us;
        bwe->owd_anchor_us = fb_min_owd_us;
        bwe->owd_win_start_us = bwe->last_owd_change_us = now_us;
        bwe->qdelay_ms = 0.0;
        return;
    }
    if (now_us - bwe->owd_win_start_us >= BWE_OWD_WIN_US) {
        bwe->owd_win_prev_us = bwe->owd_win_cur_us;
        bwe->owd_win_cur_us = fb_min_owd_us;
        bwe->owd_win_start_us = now_us;
    } else if (fb_min_owd_us < bwe->owd_win_cur_us) {
        bwe->owd_win_cur_us = fb_min_owd_us;
    }
    int64_t base_us = (bwe->owd_win_cur_us < bwe->owd_win_prev_us)
        ? bwe->owd_win_cur_us : bwe->owd_win_prev_us;
    double new_q = (double)(fb_min_owd_us - base_us) / 1000.0;
    if (new_q < 0.0) new_q = 0.0;
    int64_t anchor_diff = fb_min_owd_us - bwe->owd_anchor_us;
    if (anchor_diff < 0) anchor_diff = -anchor_diff;
    if (anchor_diff >= 3000LL) {
        bwe->owd_anchor_us = fb_min_owd_us;
        bwe->last_owd_change_us = now_us;
    } else if (new_q > 50.0 && (now_us - bwe->last_owd_change_us) >= 600000LL) {
        bwe->owd_win_cur_us = bwe->owd_win_prev_us = fb_min_owd_us;
        bwe->owd_anchor_us = fb_min_owd_us;
        bwe->owd_win_start_us = now_us;
        bwe->qdelay_high_since_us = 0;
        new_q = 0.0;
    }
    if (new_q > 95.0) {
        if (bwe->qdelay_high_since_us == 0) bwe->qdelay_high_since_us = now_us;
    } else if (new_q <= 75.0) {
        bwe->qdelay_high_since_us = 0;
    }
    bwe->qdelay_ms = new_q;
}

static int bwe_is_severe_mismatch(const tailrtc_bwe_t *bwe)
{
    return bwe->qdelay_ms > 75.0 &&
           bwe->fast_acked_bps > 0.0 &&
           bwe->sent_bps >= 2500000.0 &&
           bwe->fast_acked_bps < 0.55 * bwe->sent_bps &&
           (bwe->acked_bps <= 0.0 || bwe->acked_bps < 0.72 * bwe->sent_bps);
}

static double bwe_wan_factor(const tailrtc_bwe_t *bwe)
{
    double rtt_ms = (bwe->min_rtt_ms > 0.0) ? bwe->min_rtt_ms : bwe->rtt_ms;
    if (rtt_ms <= 20.0) return 0.0;
    if (rtt_ms >= 80.0) return 1.0;
    return (rtt_ms - 20.0) / 60.0;
}

static void aimd_update(tailrtc_bwe_t *bwe, int64_t now_us)
{
    if (bwe->last_rate_update_us == 0) {
        bwe->last_rate_update_us = now_us;
    }
    double dt_sec = (double)(now_us - bwe->last_rate_update_us) / 1e6;
    if (dt_sec < 0.0) dt_sec = 0.0;
    if (dt_sec > 1.0) dt_sec = 1.0;
    double wan_t = bwe_wan_factor(bwe);

    int idle_alr = bwe_is_idle_alr(bwe);
    if (idle_alr) {
        bwe->was_idle_alr = 1;
        bwe->burst_ramp_until_us = 0;
    } else if (bwe->was_idle_alr && bwe->sent_bps >= 0.40 * (double)bwe->delay_target_bps) {
        bwe->was_idle_alr = 0;
        bwe->idle_exit_us = now_us;
        if (!bwe->had_overuse && bwe->last_loss_rate == 0.0 && bwe->qdelay_ms < 20.0 && wan_t < 0.35) {
            bwe->burst_ramp_until_us = now_us + 1000000LL;
        }
    }
    int recent_idle = (bwe->idle_exit_us > 0 &&
                       (now_us - bwe->idle_exit_us) < 250000LL &&
                       bwe->qdelay_ms <= 135.0);
    int owd_active = (bwe->has_owd && (now_us - bwe->last_owd_change_us) < 500000LL);
    int sustained_qdelay = (owd_active && bwe->qdelay_high_since_us > 0 &&
                            (now_us - bwe->qdelay_high_since_us) >= 1000000LL);
    int semi_idle = bwe_is_semi_idle_healthy(bwe) && !sustained_qdelay;
    int rate_mismatch = owd_active && !recent_idle && bwe_is_severe_mismatch(bwe);
    if (bwe->bw_state != TAILRTC_BW_OVERUSE && !idle_alr && owd_active &&
        ((!semi_idle && bwe->qdelay_ms > 95.0) || rate_mismatch)) {
        bwe->bw_state = TAILRTC_BW_OVERUSE;
    }

    if (bwe->bw_state == TAILRTC_BW_OVERUSE) {
        bwe->bw_state = TAILRTC_BW_NORMAL;
        if (idle_alr) {
            bwe->last_rate_update_us = now_us;
            return;
        }
        int isolated_overuse = (bwe->last_overuse_us == 0 ||
                                (now_us - bwe->last_overuse_us) >= 1000000LL);
        bwe->last_overuse_us = now_us;
        if (isolated_overuse && semi_idle) {
            bwe->last_rate_update_us = now_us;
            return;
        }
        bwe->rate_state = 2; /* DECREASE */
        bwe->had_overuse = 1;
        bwe->burst_ramp_until_us = 0;
        double ref_bps = (bwe->acked_bps > 0.0)
            ? bwe->acked_bps
            : (double)bwe->delay_target_bps;
        int high_queue = (!semi_idle && owd_active && bwe->qdelay_ms > 75.0);
        if (rate_mismatch &&
            bwe->fast_acked_bps > 0.0 && bwe->fast_acked_bps < ref_bps) {
            ref_bps = bwe->fast_acked_bps;
        } else if (high_queue && bwe->fast_acked_bps > 0.0 && bwe->fast_acked_bps < ref_bps) {
            double floor_ref = 0.60 * ref_bps;
            ref_bps = (bwe->fast_acked_bps > floor_ref) ? bwe->fast_acked_bps : floor_ref;
        }
        int64_t since_dec_us = (bwe->last_decrease_us > 0) ? (now_us - bwe->last_decrease_us) : 1000000LL;
        int post_cut_feedback = (!bwe->has_fb_max_send ||
                                 bwe->last_decrease_us == 0 ||
                                 bwe->fb_max_send_us >= bwe->last_decrease_us);
        int urgent_cut = (rate_mismatch &&
                          since_dec_us >= 120000LL &&
                          0.80 * ref_bps < 0.70 * (double)bwe->delay_target_bps);
        if ((since_dec_us >= 220000LL && post_cut_feedback) ||
            since_dec_us >= 450000LL ||
            urgent_cut) {
            int sustained_overuse = (since_dec_us < 1000000LL);
            int app_limited =
                !rate_mismatch &&
                !high_queue &&
                bwe->sent_bps > 0.0 &&
                bwe->sent_bps < 0.75 * (double)bwe->delay_target_bps &&
                (bwe->acked_bps <= 0.0 || bwe->acked_bps >= 0.50 * bwe->sent_bps) &&
                ((!sustained_overuse && (bwe->qdelay_ms <= 75.0 || semi_idle) && bwe->last_loss_rate < 0.06) ||
                 (bwe->qdelay_ms <= 75.0 && bwe->last_loss_rate < 0.05 && bwe->acked_bps >= 0.70 * bwe->sent_bps));
            double candidate;
            if (app_limited) {
                candidate = 0.80 * (double)bwe->delay_target_bps;
            } else {
                candidate = 0.80 * ref_bps;
                if (!rate_mismatch && bwe->qdelay_ms <= 95.0 && bwe->last_loss_rate < 0.05 &&
                    (recent_idle || (bwe->sent_bps > 0.0 && bwe->acked_bps < 0.35 * bwe->sent_bps))) {
                    double step_floor = 0.75 * (double)bwe->delay_target_bps;
                    if (candidate < step_floor) candidate = step_floor;
                }
                if (bwe->target_bps < bwe->delay_target_bps && !rate_mismatch) {
                    double step_floor = 0.75 * (double)bwe->delay_target_bps;
                    if (candidate < step_floor) candidate = step_floor;
                }
                if (candidate > 0.80 * (double)bwe->delay_target_bps) {
                    candidate = 0.80 * (double)bwe->delay_target_bps;
                }
            }
            bwe->delay_target_bps = clamp_u32(candidate, bwe->min_bps, bwe->max_bps);
            bwe->last_decrease_us = now_us;
            bwe->last_rate_update_us = now_us;
        }
    } else if (bwe->bw_state == TAILRTC_BW_UNDERUSE || (!idle_alr && owd_active && bwe->qdelay_ms > 75.0)) {
        bwe->rate_state = 1; /* HOLD */
        bwe->last_rate_update_us = now_us;
    } else {
        /* NORMAL */
        int64_t hold_us = (bwe->qdelay_ms < 25.0 && bwe->last_loss_rate < 0.05) ? 250000LL : 400000LL;
        if (bwe->rate_state == 2 && bwe->last_decrease_us > 0 &&
            (now_us - bwe->last_decrease_us) < hold_us) {
            bwe->last_rate_update_us = now_us;
            return;
        }
        if (bwe->rate_state == 1 || bwe->rate_state == 2) {
            bwe->rate_state = 0; /* INCREASE */
        }
        int64_t reset_us = (bwe->qdelay_ms < 15.0 && bwe->last_loss_rate < 0.02)
            ? 1500000LL : 4000000LL;
        if (bwe->had_overuse && bwe->last_decrease_us > 0 &&
            now_us > bwe->last_decrease_us + reset_us &&
            bwe->last_loss_rate < 0.05) {
            bwe->had_overuse = 0;
        }
        if (dt_sec >= 0.02) {
            int64_t near_max_us = (bwe->qdelay_ms < 25.0 && bwe->last_loss_rate < 0.05) ? 350000LL : 750000LL;
            int near_max = (bwe->had_overuse && bwe->last_decrease_us > 0 &&
                            (now_us - bwe->last_decrease_us) < near_max_us);
            double next_bps;
            if (near_max) {
                next_bps = (double)bwe->delay_target_bps + 60000.0 * dt_sec;
            } else {
                double clean_growth = (bwe->delay_target_bps >= 10000000u)
                    ? (1.50 - 0.15 * wan_t) : 1.50;
                double growth_per_sec = (!bwe->had_overuse) ? clean_growth
                    : ((bwe->qdelay_ms < 15.0 && bwe->last_loss_rate < 0.05 && bwe->delay_target_bps < 3000000u) ? 2.0
                       : ((bwe->qdelay_ms < 20.0 && bwe->last_loss_rate < 0.05) ? 1.65 : 1.45));
                if (!bwe->had_overuse && bwe->burst_ramp_until_us > now_us &&
                    bwe->last_loss_rate == 0.0 && bwe->qdelay_ms < 20.0 &&
                    bwe->delay_target_bps < 16000000u) {
                    growth_per_sec = 2.0;
                }
                double mult = pow(growth_per_sec, dt_sec);
                next_bps = (double)bwe->delay_target_bps * mult + 120000.0 * dt_sec;
            }

            if (bwe->acked_bps > 0.0) {
                double clean_cap = (4.0 - 2.25 * wan_t) * bwe->acked_bps + (2000000.0 - 1000000.0 * wan_t);
                double low_rate_cap = 4.0 * bwe->acked_bps + 2000000.0;
                if (low_rate_cap > 12000000.0) low_rate_cap = 12000000.0;
                if (clean_cap < low_rate_cap) clean_cap = low_rate_cap;
                double app_cap;
                if (!bwe->had_overuse && bwe->last_loss_rate < 0.05) {
                    app_cap = clean_cap;
                } else if (bwe->last_loss_rate < 0.06) {
                    double post_cap = 2.25 * bwe->acked_bps + 1000000.0;
                    app_cap = (post_cap < clean_cap) ? post_cap : clean_cap;
                } else {
                    app_cap = 1.50 * bwe->acked_bps + 500000.0;
                }
                if (next_bps > app_cap) {
                    next_bps = (app_cap > (double)bwe->delay_target_bps)
                        ? app_cap
                        : (double)bwe->delay_target_bps;
                }
            }
            bwe->delay_target_bps = clamp_u32(next_bps, bwe->min_bps, bwe->max_bps);
            bwe->last_rate_update_us = now_us;
        }
    }
}

static void loss_controller_update(tailrtc_bwe_t *bwe, int64_t now_us, uint32_t recv_cnt, uint32_t lost_cnt)
{
    if (bwe->loss_win_start_us == 0) {
        bwe->loss_win_start_us = now_us;
    }
    bwe->loss_win_recv += recv_cnt;
    bwe->loss_win_lost += lost_cnt;

    uint32_t total = bwe->loss_win_recv + bwe->loss_win_lost;
    int64_t elapsed_us = now_us - bwe->loss_win_start_us;
    int ready = (total >= 100u) ||
                (total >= 20u && elapsed_us >= 250000LL) ||
                (total >= 20u && bwe->loss_win_lost >= 10u) ||
                (elapsed_us >= 500000LL);
    if (!ready) {
        return;
    }

    if (total > 0u) {
        double loss_rate = (double)bwe->loss_win_lost / (double)total;
        int sparse_sample = (total < 15u || bwe->loss_win_lost < 3u);
        int is_idle_alr = bwe_is_idle_alr(bwe);
        if (!sparse_sample || loss_rate < 0.02) {
            bwe->last_loss_rate = loss_rate;
        }
        if (loss_rate > 0.10 && !sparse_sample && !is_idle_alr) {
            int64_t since_any_dec = (bwe->last_decrease_us > 0) ? (now_us - bwe->last_decrease_us) : 1000000LL;
            if ((bwe->last_loss_decrease_us == 0 || (now_us - bwe->last_loss_decrease_us) >= 350000LL) &&
                since_any_dec >= 250000LL) {
                double factor = 1.0 - 0.5 * loss_rate;
                if (factor < 0.72) factor = 0.72;
                double base = (bwe->qdelay_ms > 100.0 && bwe->acked_bps > 0.0 &&
                               bwe->acked_bps < (double)bwe->target_bps)
                    ? bwe->acked_bps
                    : (double)bwe->target_bps;
                bwe->loss_target_bps = clamp_u32(base * factor, bwe->min_bps, bwe->max_bps);
                if (bwe->loss_target_bps < bwe->delay_target_bps) {
                    bwe->delay_target_bps = bwe->loss_target_bps;
                }
                bwe->had_overuse = 1;
                bwe->rate_state = 2; /* DECREASE */
                bwe->last_decrease_us = now_us;
                bwe->last_loss_decrease_us = now_us;
            }
        } else if (loss_rate < 0.02) {
            bwe->loss_target_bps = bwe->max_bps;
        } else if (loss_rate <= 0.08 && bwe->loss_target_bps < bwe->max_bps &&
                   bwe->qdelay_ms < 85.0) {
            double recovered = (double)bwe->loss_target_bps * 1.35 + 500000.0;
            bwe->loss_target_bps = clamp_u32(recovered, bwe->min_bps, bwe->max_bps);
        }
    }

    bwe->loss_win_recv = 0;
    bwe->loss_win_lost = 0;
    bwe->loss_win_start_us = now_us;
}

int tailrtc_bwe_on_twcc_feedback(tailrtc_bwe_t *bwe,
                                 const uint8_t *pkt,
                                 size_t len,
                                 int64_t now_us,
                                 uint32_t *out_new_target_bps)
{
    if (!bwe || !pkt || len < 20u) {
        return -1;
    }
    uint8_t v = (uint8_t)(pkt[0] >> 6);
    uint8_t pad = (uint8_t)((pkt[0] >> 5) & 1u);
    uint8_t fmt = (uint8_t)(pkt[0] & 0x1Fu);
    uint8_t pt = pkt[1];
    if (v != 2u || pt != 205u || fmt != 15u) {
        return -1;
    }

    size_t payload_end = len;
    if (pad) {
        uint8_t pad_len = pkt[len - 1u];
        if (pad_len == 0u || (size_t)pad_len > len - 20u) {
            return -1;
        }
        payload_end = len - (size_t)pad_len;
    }

    uint16_t base_seq = tailrtc_rd_be16(pkt + 12u);
    uint16_t pkt_count = tailrtc_rd_be16(pkt + 14u);
    if (pkt_count == 0u || pkt_count > TAILRTC_BWE_PKT_RING) {
        return -1;
    }

    /* Pre-validate all status chunks and delta byte budget BEFORE mutating any BWE state */
    uint8_t statuses[TAILRTC_BWE_PKT_RING];
    uint16_t decoded = 0u;
    size_t off = 20u;
    size_t needed_delta_bytes = 0u;

    while (decoded < pkt_count) {
        if (off + 2u > payload_end) {
            return -1;
        }
        uint16_t chunk = tailrtc_rd_be16(pkt + off);
        off += 2u;

        if ((chunk & 0x8000u) == 0u) {
            /* Run-Length Chunk */
            uint8_t sym = (uint8_t)((chunk >> 13) & 0x03u);
            uint16_t run = (uint16_t)(chunk & 0x1FFFu);
            if (run == 0u) {
                return -1;
            }
            uint16_t rem = (uint16_t)(pkt_count - decoded);
            if (run > rem) {
                run = rem;
            }
            for (uint16_t k = 0; k < run; k++) {
                statuses[decoded++] = sym;
            }
            if (sym == 1u) {
                needed_delta_bytes += (size_t)run;
            } else if (sym == 2u) {
                needed_delta_bytes += (size_t)run * 2u;
            }
        } else if ((chunk & 0x4000u) == 0u) {
            /* Status Vector Chunk: 14 x 1-bit symbols */
            for (int bit = 13; bit >= 0 && decoded < pkt_count; bit--) {
                uint8_t sym = (uint8_t)((chunk >> bit) & 1u);
                statuses[decoded++] = sym; /* 0 = not received, 1 = small delta */
                if (sym == 1u) {
                    needed_delta_bytes += 1u;
                }
            }
        } else {
            /* Status Vector Chunk: 7 x 2-bit symbols */
            for (int shift = 12; shift >= 0 && decoded < pkt_count; shift -= 2) {
                uint8_t sym = (uint8_t)((chunk >> shift) & 0x03u);
                statuses[decoded++] = sym;
                if (sym == 1u) {
                    needed_delta_bytes += 1u;
                } else if (sym == 2u) {
                    needed_delta_bytes += 2u;
                }
            }
        }
    }

    if (needed_delta_bytes > payload_end - off) {
        return -1;
    }

    /* Validation succeeded: now safe to commit reference time and per-packet updates */
    uint32_t ref_24 = ((uint32_t)pkt[16u] << 16) | ((uint32_t)pkt[17u] << 8) | (uint32_t)pkt[18u];
    if (!bwe->has_ref_time) {
        bwe->has_ref_time = 1;
        bwe->last_ref_time_24 = (int32_t)ref_24;
        bwe->ref_time_base_us = 0;
    } else {
        uint32_t diff_u = (ref_24 - (uint32_t)bwe->last_ref_time_24) & 0xFFFFFFu;
        int32_t diff_s = (diff_u & 0x800000u) ? (int32_t)(diff_u | 0xFF000000u) : (int32_t)diff_u;
        bwe->ref_time_base_us += (int64_t)diff_s * 64000LL;
        bwe->last_ref_time_24 = (int32_t)ref_24;
    }

    /* Decode receive deltas and feed delay/ack/loss estimators */
    int64_t recv_time_us = bwe->ref_time_base_us;
    int64_t fb_last_owd_us = 0;
    int has_fb_owd = 0;
    int64_t fb_max_send_us = 0;
    int has_fb_max_send = 0;
    uint32_t acked_bytes = 0u;
    uint32_t recv_cnt = 0u;
    uint32_t lost_cnt = 0u;

    for (uint16_t i = 0; i < pkt_count; i++) {
        uint8_t st = statuses[i];
        int64_t pkt_recv_us = 0;
        if (st == 1u) {
            uint8_t d = pkt[off++];
            recv_time_us += (int64_t)d * 250LL;
            pkt_recv_us = recv_time_us;
        } else if (st == 2u) {
            int16_t d = (int16_t)tailrtc_rd_be16(pkt + off);
            off += 2u;
            recv_time_us += (int64_t)d * 250LL;
            pkt_recv_us = recv_time_us;
        }

        uint16_t seq = (uint16_t)(base_seq + i);
        tailrtc_bwe_sent_pkt_t *sent = &bwe->sent_ring[seq & TAILRTC_BWE_PKT_MASK];
        if (!sent->valid || sent->twcc_seq != seq) {
            if (sent->valid && bwe->has_sent_seq) {
                uint16_t age = (uint16_t)(bwe->last_sent_seq - seq);
                int is_recent = ((int16_t)(bwe->last_sent_seq - seq) >= 0) && (age < TAILRTC_BWE_FB_WIN);
                if (is_recent && !fb_bitmap_test(bwe, seq)) {
                    fb_bitmap_set(bwe, seq);
                    if (st == 0u) {
                        lost_cnt++;
                    } else {
                        recv_cnt++;
                    }
                }
            }
            continue;
        }

        if (st == 1u || st == 2u) {
            /* reported: 0 = unreported, 1 = reported lost, 2 = reported received */
            if (sent->reported != 2u) {
                sent->reported = 2u;
                fb_bitmap_set(bwe, seq);
                acked_bytes += sent->size_bytes;
                recv_cnt++;
                int64_t owd_us = pkt_recv_us - sent->send_time_us;
                fb_last_owd_us = owd_us;
                has_fb_owd = 1;
                if (!has_fb_max_send || sent->send_time_us > fb_max_send_us) {
                    fb_max_send_us = sent->send_time_us;
                    has_fb_max_send = 1;
                }
                burst_add_packet(bwe, sent->send_time_us, pkt_recv_us);
            }
        } else if (st == 3u) {
            /* Packet received, no delta (draft-holmer-rmcat): count as received/acked */
            if (sent->reported != 2u) {
                sent->reported = 2u;
                fb_bitmap_set(bwe, seq);
                acked_bytes += sent->size_bytes;
                recv_cnt++;
            }
        } else {
            if (sent->reported == 0u) {
                sent->reported = 1u;
                fb_bitmap_set(bwe, seq);
                lost_cnt++;
            }
        }
    }

    if (has_fb_owd) owd_update(bwe, now_us, fb_last_owd_us);
    if (has_fb_max_send) {
        bwe->fb_max_send_us = fb_max_send_us;
        bwe->has_fb_max_send = 1;
    }
    ack_estimator_update(bwe, now_us, acked_bytes);
    aimd_update(bwe, now_us);
    loss_controller_update(bwe, now_us, recv_cnt, lost_cnt);

    uint32_t combined = (bwe->delay_target_bps < bwe->loss_target_bps) ? bwe->delay_target_bps : bwe->loss_target_bps;
    int sustained_qdelay = (bwe->has_owd && (now_us - bwe->last_owd_change_us) < 500000LL &&
                            bwe->qdelay_high_since_us > 0 &&
                            (now_us - bwe->qdelay_high_since_us) >= 1000000LL);
    if (!bwe_is_idle_alr(bwe) && (!bwe_is_semi_idle_healthy(bwe) || sustained_qdelay) && bwe->had_overuse &&
        (now_us - bwe->last_owd_change_us) < 500000LL &&
        (bwe->qdelay_ms > 130.0 || bwe_is_severe_mismatch(bwe))) {
        double drain_factor = (bwe->qdelay_ms > 150.0) ? 0.35 : 0.55;
        double drain_ref = (bwe->acked_bps > 0.0) ? bwe->acked_bps : (double)combined;
        if (bwe->fast_acked_bps > 0.0 && bwe->fast_acked_bps < drain_ref &&
            bwe->sent_bps >= 2500000.0 && bwe->fast_acked_bps < 0.38 * bwe->sent_bps) {
            drain_ref = bwe->fast_acked_bps;
        }
        uint32_t drain_bps = clamp_u32(drain_ref * drain_factor, bwe->min_bps, bwe->max_bps);
        uint32_t drain_floor = clamp_u32(0.55 * (double)bwe->delay_target_bps, bwe->min_bps, bwe->max_bps);
        if (drain_bps < drain_floor) drain_bps = drain_floor;
        if (drain_bps < combined) combined = drain_bps;
    }
    bwe->target_bps = clamp_u32((double)combined, bwe->min_bps, bwe->max_bps);

    /* Notify when bitrate changes by > 5% or every 200 ms if changed */
    uint32_t prev = bwe->last_notified_bps;
    uint32_t diff = (bwe->target_bps > prev) ? (bwe->target_bps - prev) : (prev - bwe->target_bps);
    int significant = (prev == 0u) || (diff * 20u >= prev); /* >= 5% */
    int periodic = (bwe->target_bps != prev) && (bwe->last_notify_us == 0 || (now_us - bwe->last_notify_us) >= 200000LL);

    if (significant || periodic) {
        bwe->last_notified_bps = bwe->target_bps;
        bwe->last_notify_us = now_us;
        if (out_new_target_bps) *out_new_target_bps = bwe->target_bps;
        return 1;
    }
    return 0;
}
