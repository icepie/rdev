#include "tailrtc_internal.h"
#include "test_common.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SIM_FB_INTERVAL_US 50000LL
#define SIM_MAX_PKT_BYTES  1200u
#define DEFAULT_NUM_SEEDS  200
#define DEFAULT_TRAJ_SEC   45.0

typedef struct {
    double cap_bps;
    double prop_one_way_ms;
    double queue_max_ms;
    double loss_rate;
    int blackout;
    double wifi_jitter_period_ms;
    double wifi_jitter_stall_ms;
    double demand_bps;
    double vbr_fill;
} sim_net_t;

typedef struct {
    uint32_t target_bps;
    double sent_bps;
    double queue_ms;
} sim_sample_t;

typedef struct {
    uint64_t rng;
    tailrtc_bwe_t bwe;
    int64_t frame_us;
    int64_t now_us;
    uint16_t next_seq;
    double byte_credit;

    int64_t queue_drain_us;
    double cur_queue_ms;

    int64_t next_stall_us;
    int64_t stall_start_us;
    int64_t stall_ramp_us;
    int64_t stall_drain_us;
    double stall_peak_ms;

    struct {
        uint16_t seq;
        int64_t recv_us;
    } inflight[8192];
    int inflight_head;
    int inflight_tail;

    struct {
        uint16_t seq;
        int64_t recv_us;
        uint8_t valid;
    } rx_ring[4096];
    int has_rx;
    uint16_t highest_rx_seq;
    uint16_t next_fb_seq;
    int64_t last_fb_us;
    uint8_t fb_pkt_cnt;

    struct {
        int64_t deliver_us;
        size_t len;
        uint8_t buf[2048];
    } fb_q[64];
    int fb_q_head;
    int fb_q_tail;
} sim_t;

static sim_t g_sim;

static uint64_t rng_next(uint64_t *state)
{
    uint64_t x = *state;
    if (x == 0) x = 0x9e3779b97f4a7c15ULL;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * 2685821657736338717ULL;
}

static double rng_uniform(uint64_t *state)
{
    return (double)(rng_next(state) >> 11) * (1.0 / 9007199254740992.0);
}

static double rng_range(uint64_t *state, double lo, double hi)
{
    return lo + (hi - lo) * rng_uniform(state);
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void sim_init(sim_t *s, uint64_t seed, int fps)
{
    memset(s, 0, sizeof(*s));
    s->rng = seed ? seed : 1ULL;
    tailrtc_bwe_init(&s->bwe, 300000u, 25000000u);
    s->frame_us = 1000000LL / (int64_t)fps;
    s->now_us = 1000000LL;
    s->queue_drain_us = s->now_us;
    s->last_fb_us = s->now_us;
}

static double wifi_jitter_delay_ms(sim_t *s, const sim_net_t *net, int64_t t_us)
{
    if (net->wifi_jitter_period_ms <= 0.0 || net->wifi_jitter_stall_ms <= 0.0) {
        s->next_stall_us = 0;
        return 0.0;
    }
    if (s->next_stall_us == 0) {
        double scale = 0.7 + 0.6 * rng_uniform(&s->rng);
        s->next_stall_us = t_us + (int64_t)(net->wifi_jitter_period_ms * 1000.0 * scale);
    }
    if (t_us >= s->next_stall_us) {
        s->stall_start_us = t_us;
        s->stall_ramp_us = 180000LL;
        s->stall_drain_us = 60000LL;
        s->stall_peak_ms = net->wifi_jitter_stall_ms * (0.85 + 0.30 * rng_uniform(&s->rng));
        double scale = 0.7 + 0.6 * rng_uniform(&s->rng);
        s->next_stall_us = t_us + (int64_t)(net->wifi_jitter_period_ms * 1000.0 * scale);
        if (s->next_stall_us < t_us + s->stall_ramp_us + s->stall_drain_us + 100000LL) {
            s->next_stall_us = t_us + s->stall_ramp_us + s->stall_drain_us + 100000LL;
        }
    }
    if (s->stall_start_us > 0 && t_us >= s->stall_start_us) {
        int64_t dt = t_us - s->stall_start_us;
        if (dt < s->stall_ramp_us) {
            return s->stall_peak_ms * ((double)dt / (double)s->stall_ramp_us);
        }
        dt -= s->stall_ramp_us;
        if (dt < s->stall_drain_us) {
            return s->stall_peak_ms * (1.0 - (double)dt / (double)s->stall_drain_us);
        }
    }
    return 0.0;
}

static size_t build_twcc_packet(sim_t *s, uint16_t base_seq, uint16_t count,
                                uint8_t *out, size_t out_cap)
{
    if (count == 0u || out_cap < 24u) return 0;
    if (count > 512u) count = 512u;

    int64_t first_recv_us = -1;
    for (uint16_t i = 0; i < count; i++) {
        uint16_t seq = (uint16_t)(base_seq + i);
        if (s->rx_ring[seq & 4095u].valid && s->rx_ring[seq & 4095u].seq == seq) {
            first_recv_us = s->rx_ring[seq & 4095u].recv_us;
            break;
        }
    }
    if (first_recv_us < 0) return 0;

    int64_t ref_64ms = first_recv_us / 64000LL;
    int64_t cur_us = ref_64ms * 64000LL;
    uint8_t syms[512];
    int16_t deltas[512];
    size_t delta_bytes = 0;

    for (uint16_t i = 0; i < count; i++) {
        uint16_t seq = (uint16_t)(base_seq + i);
        if (s->rx_ring[seq & 4095u].valid && s->rx_ring[seq & 4095u].seq == seq) {
            int64_t d250 = (s->rx_ring[seq & 4095u].recv_us - cur_us) / 250LL;
            if (d250 >= 0 && d250 <= 255) {
                syms[i] = 1u;
                deltas[i] = (int16_t)d250;
                delta_bytes += 1u;
            } else {
                if (d250 < -32768) d250 = -32768;
                if (d250 > 32767) d250 = 32767;
                syms[i] = 2u;
                deltas[i] = (int16_t)d250;
                delta_bytes += 2u;
            }
            cur_us += (int64_t)deltas[i] * 250LL;
        } else {
            syms[i] = 0u;
            deltas[i] = 0;
        }
    }

    size_t num_chunks = ((size_t)count + 6u) / 7u;
    size_t total_len = 20u + num_chunks * 2u + delta_bytes;
    if (total_len > out_cap) return 0;

    memset(out, 0, 20u);
    out[0] = (uint8_t)((2u << 6) | 15u);
    out[1] = 205u;
    wr_be16(out + 2, (uint16_t)((total_len + 3u) / 4u - 1u));
    wr_be16(out + 12, base_seq);
    wr_be16(out + 14, count);
    uint32_t ref24 = (uint32_t)(ref_64ms & 0xFFFFFFLL);
    out[16] = (uint8_t)((ref24 >> 16) & 0xFFu);
    out[17] = (uint8_t)((ref24 >> 8) & 0xFFu);
    out[18] = (uint8_t)(ref24 & 0xFFu);
    out[19] = s->fb_pkt_cnt++;

    size_t off = 20u;
    for (size_t c = 0; c < num_chunks; c++) {
        uint16_t chunk = 0xC000u;
        for (int k = 0; k < 7; k++) {
            size_t idx = c * 7u + (size_t)k;
            uint8_t sym = (idx < count) ? syms[idx] : 0u;
            chunk |= (uint16_t)((uint16_t)sym << (12 - 2 * k));
        }
        wr_be16(out + off, chunk);
        off += 2u;
    }
    for (uint16_t i = 0; i < count; i++) {
        if (syms[i] == 1u) {
            out[off++] = (uint8_t)deltas[i];
        } else if (syms[i] == 2u) {
            wr_be16(out + off, (uint16_t)deltas[i]);
            off += 2u;
        }
    }
    return off;
}

static void sim_step_frame(sim_t *s, const sim_net_t *net, sim_sample_t *out)
{
    s->now_us += s->frame_us;

    /* 1. Deliver arrived TWCC feedback to BWE */
    while (s->fb_q_head != s->fb_q_tail) {
        if (s->fb_q[s->fb_q_head].deliver_us > s->now_us) break;
        uint32_t new_bps = 0;
        tailrtc_bwe_on_twcc_feedback(&s->bwe,
                                     s->fb_q[s->fb_q_head].buf,
                                     s->fb_q[s->fb_q_head].len,
                                     s->fb_q[s->fb_q_head].deliver_us,
                                     &new_bps);
        s->fb_q_head = (s->fb_q_head + 1) & 63;
    }

    /* 2. Encoder demand model: 0.80x encoder cap * vbr_fill */
    double fill = (net->vbr_fill > 0.0) ? net->vbr_fill : 0.75;
    double enc_cap_bps = 0.80 * (double)s->bwe.target_bps * fill;
    double send_bps = (net->demand_bps < enc_cap_bps) ? net->demand_bps : enc_cap_bps;
    if (send_bps < 50000.0 && net->demand_bps > 0.0) {
        send_bps = (net->demand_bps < 50000.0) ? net->demand_bps : 50000.0;
    }

    s->byte_credit += send_bps * ((double)s->frame_us / 1e6) / 8.0;
    uint32_t frame_bytes = (uint32_t)s->byte_credit;
    if (frame_bytes >= 200u) {
        s->byte_credit -= (double)frame_bytes;
    } else {
        frame_bytes = 0u;
    }

    /* 3. Packetize and transmit through FIFO bottleneck + Wi-Fi jitter + loss */
    uint32_t npkts = (frame_bytes + SIM_MAX_PKT_BYTES - 1u) / SIM_MAX_PKT_BYTES;
    double cap_bps = (net->cap_bps > 10000.0) ? net->cap_bps : 10000.0;
    double qmax_us = (net->queue_max_ms > 10.0) ? (net->queue_max_ms * 1000.0) : 1500000.0;
    int64_t pace_span_us = (s->frame_us < 4000LL) ? s->frame_us : 4000LL;

    for (uint32_t k = 0; k < npkts; k++) {
        uint16_t sz = (frame_bytes > SIM_MAX_PKT_BYTES)
            ? (uint16_t)SIM_MAX_PKT_BYTES
            : (uint16_t)frame_bytes;
        frame_bytes -= sz;

        int64_t pace_us = (npkts > 1u) ? ((int64_t)k * pace_span_us / (int64_t)npkts) : 0LL;
        int64_t send_us = s->now_us + pace_us;
        uint16_t seq = s->next_seq++;

        tailrtc_bwe_on_packet_sent(&s->bwe, seq, send_us, sz, 0);

        if (s->queue_drain_us < send_us) s->queue_drain_us = send_us;
        int64_t q_wait_us = s->queue_drain_us - send_us;
        int64_t ser_us = (int64_t)(((double)sz * 8.0 * 1e6) / cap_bps);
        if (ser_us < 1LL) ser_us = 1LL;

        if (net->blackout || (double)(q_wait_us + ser_us) > qmax_us) {
            s->rx_ring[seq & 4095u].valid = 0;
            continue;
        }
        s->queue_drain_us += ser_us;

        if (net->loss_rate > 0.0 && rng_uniform(&s->rng) < net->loss_rate) {
            s->rx_ring[seq & 4095u].valid = 0;
            continue;
        }

        double jitter_ms = wifi_jitter_delay_ms(s, net, s->queue_drain_us);
        int64_t recv_us = s->queue_drain_us +
                          (int64_t)((net->prop_one_way_ms + jitter_ms) * 1000.0);
        int next_inf = (s->inflight_tail + 1) & 8191;
        if (next_inf != s->inflight_head) {
            s->inflight[s->inflight_tail].seq = seq;
            s->inflight[s->inflight_tail].recv_us = recv_us;
            s->inflight_tail = next_inf;
        }
    }

    s->cur_queue_ms = (s->queue_drain_us > s->now_us)
        ? (double)(s->queue_drain_us - s->now_us) / 1000.0
        : 0.0;

    /* 4. Deliver arrivals to receiver and emit TWCC feedback if due */
    while (s->inflight_head != s->inflight_tail) {
        if (s->inflight[s->inflight_head].recv_us > s->now_us) break;
        uint16_t seq = s->inflight[s->inflight_head].seq;
        int64_t recv_us = s->inflight[s->inflight_head].recv_us;
        s->inflight_head = (s->inflight_head + 1) & 8191;

        s->rx_ring[seq & 4095u].seq = seq;
        s->rx_ring[seq & 4095u].recv_us = recv_us;
        s->rx_ring[seq & 4095u].valid = 1;
        if (!s->has_rx) {
            s->has_rx = 1;
            s->highest_rx_seq = seq;
            s->next_fb_seq = seq;
        } else if ((int16_t)(seq - s->highest_rx_seq) > 0) {
            s->highest_rx_seq = seq;
        }
    }

    if (s->has_rx && (s->now_us - s->last_fb_us >= SIM_FB_INTERVAL_US) &&
        (int16_t)(s->highest_rx_seq - s->next_fb_seq) >= 0) {
        uint16_t span = (uint16_t)(s->highest_rx_seq - s->next_fb_seq + 1u);
        if (span > 400u) {
            s->next_fb_seq = (uint16_t)(s->highest_rx_seq - 399u);
            span = 400u;
        }
        int next_tail = (s->fb_q_tail + 1) & 63;
        if (next_tail != s->fb_q_head) {
            size_t len = build_twcc_packet(s, s->next_fb_seq, span,
                                           s->fb_q[s->fb_q_tail].buf,
                                           sizeof(s->fb_q[s->fb_q_tail].buf));
            if (len > 0u) {
                s->fb_q[s->fb_q_tail].len = len;
                s->fb_q[s->fb_q_tail].deliver_us =
                    s->now_us + (int64_t)(net->prop_one_way_ms * 1000.0);
                s->fb_q_tail = next_tail;
            }
        }
        s->next_fb_seq = (uint16_t)(s->highest_rx_seq + 1u);
        s->last_fb_us = s->now_us;
    }

    if (!net->blackout) {
        tailrtc_bwe_on_rtt(&s->bwe, 2.0 * net->prop_one_way_ms + s->cur_queue_ms, s->now_us);
    }
    out->target_bps = s->bwe.target_bps;
    out->sent_bps = s->bwe.sent_bps;
    out->queue_ms = s->cur_queue_ms;
}

typedef enum {
    NET_CLEAN = 0,
    NET_WIFI_JITTER,
    NET_WIFI_BURST_JITTER,
    NET_NARROW_BOTTLENECK,
    NET_BUFFERBLOAT_LOSS,
    NET_TUNNEL_BLACKOUT,
    NET_HIGH_RTT_MILD_LOSS,
    NET_COUNT
} net_regime_t;

typedef enum {
    SRC_DEEP_IDLE = 0,
    SRC_SEMI_IDLE_4K,
    SRC_ACTIVE_4K
} src_regime_t;

static const char *net_name(net_regime_t r)
{
    switch (r) {
    case NET_CLEAN:              return "CLEAN";
    case NET_WIFI_JITTER:        return "WIFI_JITTER";
    case NET_WIFI_BURST_JITTER:  return "WIFI_BURST_JITTER";
    case NET_NARROW_BOTTLENECK:  return "NARROW_BOTTLENECK";
    case NET_BUFFERBLOAT_LOSS:   return "BUFFERBLOAT_LOSS";
    case NET_TUNNEL_BLACKOUT:    return "TUNNEL_BLACKOUT";
    case NET_HIGH_RTT_MILD_LOSS: return "HIGH_RTT_MILD_LOSS";
    default:                     return "UNKNOWN";
    }
}

static const char *src_name(src_regime_t r)
{
    switch (r) {
    case SRC_DEEP_IDLE:    return "DEEP_IDLE";
    case SRC_SEMI_IDLE_4K: return "SEMI_IDLE_4K";
    case SRC_ACTIVE_4K:    return "ACTIVE_4K";
    default:               return "UNKNOWN";
    }
}

static void pick_net_regime(uint64_t *rng, net_regime_t prev,
                            net_regime_t *out_r, sim_net_t *net, double *out_dur_s)
{
    double u = rng_uniform(rng);
    net_regime_t r;
    if (prev == NET_TUNNEL_BLACKOUT || prev == NET_BUFFERBLOAT_LOSS || prev == NET_NARROW_BOTTLENECK) {
        r = (u < 0.55) ? NET_CLEAN : (net_regime_t)(rng_next(rng) % NET_COUNT);
    } else {
        if (u < 0.28) r = NET_CLEAN;
        else if (u < 0.44) r = NET_WIFI_JITTER;
        else if (u < 0.54) r = NET_WIFI_BURST_JITTER;
        else if (u < 0.70) r = NET_NARROW_BOTTLENECK;
        else if (u < 0.82) r = NET_BUFFERBLOAT_LOSS;
        else if (u < 0.91) r = NET_TUNNEL_BLACKOUT;
        else r = NET_HIGH_RTT_MILD_LOSS;
    }

    net->blackout = 0;
    net->loss_rate = 0.0;
    net->wifi_jitter_period_ms = 0.0;
    net->wifi_jitter_stall_ms = 0.0;
    net->queue_max_ms = 1500.0;

    switch (r) {
    case NET_CLEAN:
        net->cap_bps = rng_range(rng, 15e6, 25e6);
        net->prop_one_way_ms = rng_range(rng, 5.0, 40.0);
        *out_dur_s = rng_range(rng, 8.0, 14.0);
        break;
    case NET_WIFI_JITTER:
        net->cap_bps = rng_range(rng, 18e6, 25e6);
        net->prop_one_way_ms = rng_range(rng, 8.0, 30.0);
        net->wifi_jitter_period_ms = rng_range(rng, 1800.0, 2800.0);
        net->wifi_jitter_stall_ms = rng_range(rng, 60.0, 120.0);
        *out_dur_s = rng_range(rng, 8.0, 14.0);
        break;
    case NET_WIFI_BURST_JITTER:
        net->cap_bps = rng_range(rng, 18e6, 25e6);
        net->prop_one_way_ms = rng_range(rng, 8.0, 25.0);
        net->wifi_jitter_period_ms = rng_range(rng, 550.0, 850.0);
        net->wifi_jitter_stall_ms = rng_range(rng, 70.0, 120.0);
        *out_dur_s = rng_range(rng, 6.0, 12.0);
        break;
    case NET_NARROW_BOTTLENECK:
        net->cap_bps = rng_range(rng, 0.8e6, 2.2e6);
        net->prop_one_way_ms = rng_range(rng, 10.0, 50.0);
        net->queue_max_ms = 2500.0;
        *out_dur_s = rng_range(rng, 8.0, 14.0);
        break;
    case NET_BUFFERBLOAT_LOSS:
        net->cap_bps = rng_range(rng, 8e6, 20e6);
        net->prop_one_way_ms = rng_range(rng, 15.0, 50.0);
        net->loss_rate = rng_range(rng, 0.16, 0.28);
        net->queue_max_ms = 1500.0;
        *out_dur_s = rng_range(rng, 5.0, 8.0);
        break;
    case NET_TUNNEL_BLACKOUT:
        net->cap_bps = 20e6;
        net->prop_one_way_ms = 20.0;
        net->blackout = 1;
        *out_dur_s = rng_range(rng, 1.5, 3.5);
        break;
    case NET_HIGH_RTT_MILD_LOSS:
        net->cap_bps = rng_range(rng, 15e6, 25e6);
        net->prop_one_way_ms = rng_range(rng, 65.0, 100.0);
        net->loss_rate = rng_range(rng, 0.005, 0.015);
        *out_dur_s = rng_range(rng, 8.0, 14.0);
        break;
    default:
        break;
    }
    *out_r = r;
}

static void pick_src_regime(uint64_t *rng, src_regime_t *out_s, sim_net_t *net, double *out_dur_s)
{
    double u = rng_uniform(rng);
    src_regime_t sr = (u < 0.22) ? SRC_DEEP_IDLE : ((u < 0.48) ? SRC_SEMI_IDLE_4K : SRC_ACTIVE_4K);
    switch (sr) {
    case SRC_DEEP_IDLE:
        net->demand_bps = rng_range(rng, 120e3, 350e3);
        net->vbr_fill = 0.75;
        *out_dur_s = rng_range(rng, 6.0, 12.0);
        break;
    case SRC_SEMI_IDLE_4K:
        net->demand_bps = rng_range(rng, 1.2e6, 2.45e6);
        net->vbr_fill = 0.75;
        *out_dur_s = rng_range(rng, 6.0, 12.0);
        break;
    case SRC_ACTIVE_4K:
        net->demand_bps = rng_range(rng, 14e6, 22e6);
        net->vbr_fill = rng_range(rng, 0.45, 0.80);
        *out_dur_s = rng_range(rng, 8.0, 14.0);
        break;
    }
    *out_s = sr;
}

static int run_trajectory(uint64_t seed, double total_sec)
{
    static const int fps_choices[3] = { 30, 60, 120 };
    int fps = fps_choices[seed % 3u];
    uint64_t rng = seed * 6364136223846793005ULL + 1442695040888963407ULL;

    sim_init(&g_sim, seed ^ 0xA5A5A5A5ULL, fps);

    sim_net_t net;
    memset(&net, 0, sizeof(net));
    net_regime_t cur_net = NET_CLEAN, prev_net = NET_CLEAN;
    src_regime_t cur_src = SRC_ACTIVE_4K, prev_src = SRC_ACTIVE_4K;

    net.cap_bps = 22e6;
    net.prop_one_way_ms = 15.0;
    net.queue_max_ms = 1500.0;
    net.demand_bps = 18e6;
    net.vbr_fill = 0.75;
    double net_rem = 5.0;
    double src_rem = 5.0;

    double clean_active_s = 0.0;
    double q_high_s = 0.0;
    double heavy_loss_s = 0.0;
    uint32_t heavy_loss_start_tgt = 0;
    int needs_liveness = 0;
    double liveness_clean_s = 0.0;
    double uncongested_idle_s = 0.0;
    uint32_t uncongested_entry_tgt = 0;

    double dt = (double)g_sim.frame_us / 1e6;
    int total_frames = (int)(total_sec / dt);

    for (int f = 0; f < total_frames; f++) {
        double t_s = f * dt;

        net_rem -= dt;
        if (net_rem <= 0.0) {
            prev_net = cur_net;
            pick_net_regime(&rng, cur_net, &cur_net, &net, &net_rem);
            clean_active_s = 0.0;
            heavy_loss_s = 0.0;
            uncongested_idle_s = 0.0;
        }
        src_rem -= dt;
        if (src_rem <= 0.0) {
            prev_src = cur_src;
            pick_src_regime(&rng, &cur_src, &net, &src_rem);
            uncongested_idle_s = 0.0;
        }

        sim_sample_t smp;
        sim_step_frame(&g_sim, &net, &smp);

        /* Invariant 1a: Utilization / No Starvation in clean active windows */
        int is_clean_active = (!net.blackout && net.loss_rate < 0.02 &&
                               net.wifi_jitter_period_ms == 0.0 &&
                               net.cap_bps >= 12e6 && net.demand_bps >= 10e6);
        if (is_clean_active) {
            clean_active_s += dt;
            double goal = 0.50 * (net.cap_bps < net.demand_bps ? net.cap_bps : net.demand_bps);
            if (clean_active_s >= 9.0 && (double)smp.target_bps < goal) {
                fprintf(stderr,
                        "[FAIL] seed=%llu fps=%d t=%.2fs INV1_NO_STARVATION_UTIL [%s->%s / %s->%s] "
                        "tgt=%.2fM < goal=%.2fM after %.1fs (cap=%.1fM dem=%.1fM fill=%.2f)\n",
                        (unsigned long long)seed, fps, t_s,
                        net_name(prev_net), net_name(cur_net), src_name(prev_src), src_name(cur_src),
                        smp.target_bps / 1e6, goal / 1e6, clean_active_s,
                        net.cap_bps / 1e6, net.demand_bps / 1e6, net.vbr_fill);
                return 1;
            }
        } else {
            clean_active_s = 0.0;
        }

        /* Invariant 1b: No uncongested idle/semi-idle starvation collapse */
        int is_uncongested_alr = (!net.blackout && net.loss_rate < 0.02 &&
                                  smp.queue_ms < 25.0 && net.cap_bps >= 15e6 &&
                                  ((cur_src == SRC_DEEP_IDLE) ||
                                   (cur_src == SRC_SEMI_IDLE_4K && cur_net == NET_WIFI_JITTER)));
        if (is_uncongested_alr) {
            double prev_idle_s = uncongested_idle_s;
            uncongested_idle_s += dt;
            /* Latch entry target after 1.0 s settle so in-flight feedback from a
             * preceding blackout or heavy-loss regime has flushed. */
            if (prev_idle_s < 1.0 && uncongested_idle_s >= 1.0) {
                uncongested_entry_tgt = smp.target_bps;
            }
            if (uncongested_idle_s >= 1.0 &&
                uncongested_entry_tgt >= 10000000u && smp.target_bps < 3500000u) {
                fprintf(stderr,
                        "[FAIL] seed=%llu fps=%d t=%.2fs INV1_IDLE_COLLAPSE [%s->%s / %s->%s] "
                        "entry=%.2fM -> tgt=%.2fM (q=%.1fms dem=%.2fM stall=%.0fms)\n",
                        (unsigned long long)seed, fps, t_s,
                        net_name(prev_net), net_name(cur_net), src_name(prev_src), src_name(cur_src),
                        uncongested_entry_tgt / 1e6, smp.target_bps / 1e6,
                        smp.queue_ms, net.demand_bps / 1e6, net.wifi_jitter_stall_ms);
                return 1;
            }
        } else {
            uncongested_idle_s = 0.0;
        }

        /* Invariant 2a: No Queue Runaway (Delay Congestion Control) */
        if (!net.blackout && smp.queue_ms > 700.0 && smp.target_bps > 350000u) {
            q_high_s += dt;
            if (q_high_s >= 4.0) {
                fprintf(stderr,
                        "[FAIL] seed=%llu fps=%d t=%.2fs INV2_QUEUE_RUNAWAY [%s->%s / %s->%s] "
                        "q=%.1fms >700ms for %.1fs (cap=%.2fM sent=%.2fM tgt=%.2fM)\n",
                        (unsigned long long)seed, fps, t_s,
                        net_name(prev_net), net_name(cur_net), src_name(prev_src), src_name(cur_src),
                        smp.queue_ms, q_high_s, net.cap_bps / 1e6,
                        smp.sent_bps / 1e6, smp.target_bps / 1e6);
                return 1;
            }
        } else {
            q_high_s = 0.0;
        }

        /* Invariant 2b: Loss-Based Congestion Response */
        if (!net.blackout && net.loss_rate >= 0.15 && smp.sent_bps >= 1.5e6) {
            if (heavy_loss_s == 0.0) heavy_loss_start_tgt = smp.target_bps;
            heavy_loss_s += dt;
            if (heavy_loss_s >= 3.5 && heavy_loss_start_tgt >= 6000000u &&
                smp.target_bps > (uint32_t)(0.85 * (double)heavy_loss_start_tgt)) {
                fprintf(stderr,
                        "[FAIL] seed=%llu fps=%d t=%.2fs INV2_NO_LOSS_BACKOFF [%s->%s / %s->%s] "
                        "loss=%.0f%% for %.1fs: %.2fM -> %.2fM (sent=%.2fM)\n",
                        (unsigned long long)seed, fps, t_s,
                        net_name(prev_net), net_name(cur_net), src_name(prev_src), src_name(cur_src),
                        net.loss_rate * 100.0, heavy_loss_s,
                        heavy_loss_start_tgt / 1e6, smp.target_bps / 1e6, smp.sent_bps / 1e6);
                return 1;
            }
        } else {
            heavy_loss_s = 0.0;
        }

        /* Invariant 3: Liveness / Recovery after blackout, heavy loss, or trough */
        if (net.blackout || net.loss_rate >= 0.15 || smp.target_bps < 2000000u) {
            needs_liveness = 1;
            liveness_clean_s = 0.0;
        } else if (needs_liveness && is_clean_active) {
            liveness_clean_s += dt;
            double goal = 0.50 * (net.cap_bps < net.demand_bps ? net.cap_bps : net.demand_bps);
            if ((double)smp.target_bps >= goal) {
                needs_liveness = 0;
                liveness_clean_s = 0.0;
            } else if (liveness_clean_s >= 10.0) {
                fprintf(stderr,
                        "[FAIL] seed=%llu fps=%d t=%.2fs INV3_NO_LIVENESS [%s->%s / %s->%s] "
                        "tgt=%.2fM < goal=%.2fM after %.1fs clean\n",
                        (unsigned long long)seed, fps, t_s,
                        net_name(prev_net), net_name(cur_net), src_name(prev_src), src_name(cur_src),
                        smp.target_bps / 1e6, goal / 1e6, liveness_clean_s);
                return 1;
            }
        } else {
            liveness_clean_s = 0.0;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    int num_seeds = (argc > 1) ? atoi(argv[1]) : DEFAULT_NUM_SEEDS;
    double traj_sec = (argc > 2) ? atof(argv[2]) : DEFAULT_TRAJ_SEC;
    if (num_seeds < 1) num_seeds = DEFAULT_NUM_SEEDS;
    if (traj_sec < 10.0) traj_sec = DEFAULT_TRAJ_SEC;

    clock_t t0 = clock();
    int failed = 0;
    for (int seed = 1; seed <= num_seeds; seed++) {
        if (run_trajectory((uint64_t)seed, traj_sec) != 0) {
            failed++;
        }
    }
    double wall_ms = (double)(clock() - t0) * 1000.0 / (double)CLOCKS_PER_SEC;

    printf("test_bwe_chaos: %d/%d PASS (%.1f sim-min across 30/60/120 fps in %.1f ms)\n",
           num_seeds - failed, num_seeds, (num_seeds * traj_sec) / 60.0, wall_ms);
    CHECK(failed == 0);
    return 0;
}
