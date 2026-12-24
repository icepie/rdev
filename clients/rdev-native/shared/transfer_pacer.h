#pragma once

#include <stdbool.h>
#include <stdint.h>

#define TR_PACER_BITRATE_DROP_PERCENT  5
#define TR_PACER_INITIAL_BYTES_PER_SEC (2048ULL * 1024)
#define TR_PACER_MIN_BYTES_PER_SEC     (512ULL * 1024)
#define TR_PACER_MAX_BYTES_PER_SEC     (32768ULL * 1024)
#define TR_PACER_COOLDOWN_NS           500000000ULL
#define TR_PACER_RECOVERY_DELAY_NS     2000000000ULL
#define TR_PACER_RECOVERY_STEP_NS      1000000000ULL
#define TR_PACER_MAX_BURST_NS          20000000ULL
#define TR_PACER_MIN_WAIT_NS           1000000ULL
#define TR_PACER_MAX_WAIT_NS           250000000ULL
#define TR_PACER_ABORT_SLICE_NS        50000000ULL

typedef struct {
    uint64_t last_congestion_ns;
    uint64_t last_adjust_ns;
    uint64_t next_allowed_ns;
} tr_pacer_clock_t;

static inline bool tr_pacer_bitrate_dropped(int64_t previous, int64_t current) {
    return previous > 0 && current * 100 <= previous * (100 - TR_PACER_BITRATE_DROP_PERCENT);
}

static inline uint64_t tr_pacer_congest(tr_pacer_clock_t *clock, uint64_t cap, uint64_t now) {
    clock->last_congestion_ns = now;
    if (cap && (now < clock->last_adjust_ns || now - clock->last_adjust_ns < TR_PACER_COOLDOWN_NS)) {
        return cap;
    }
    clock->last_adjust_ns = now;
    if (!cap) return TR_PACER_INITIAL_BYTES_PER_SEC;
    return cap / 2 < TR_PACER_MIN_BYTES_PER_SEC ? TR_PACER_MIN_BYTES_PER_SEC : cap / 2;
}

static inline uint64_t tr_pacer_recover(tr_pacer_clock_t *clock, uint64_t cap, uint64_t now) {
    const uint64_t start = clock->last_congestion_ns + TR_PACER_RECOVERY_DELAY_NS;
    if (now < start) return cap;

    uint64_t base = start - TR_PACER_RECOVERY_STEP_NS;
    if (clock->last_adjust_ns > base) base = clock->last_adjust_ns;
    if (now < base) return cap;

    const uint64_t steps = (now - base) / TR_PACER_RECOVERY_STEP_NS;
    if (!steps) return cap;
    for (uint64_t i = 0; i < steps; ++i) {
        cap += cap / 2;
        if (cap >= TR_PACER_MAX_BYTES_PER_SEC) return 0;
    }
    clock->last_adjust_ns = base + steps * TR_PACER_RECOVERY_STEP_NS;
    return cap;
}

// Caller holds the transfer lock. Zero cap means unlimited.
static inline uint64_t tr_pacer_reserve(tr_pacer_clock_t *clock, uint64_t *cap,
                                         uint64_t now, uint64_t bytes) {
    if (!bytes || !*cap) return 0;
    *cap = tr_pacer_recover(clock, *cap, now);
    if (!*cap) {
        clock->next_allowed_ns = 0;
        return 0;
    }
    const uint64_t slot = bytes > UINT64_MAX / 1000000000ULL
        ? TR_PACER_MAX_WAIT_NS : bytes * 1000000000ULL / *cap;
    const uint64_t floor_ns = now > TR_PACER_MAX_BURST_NS ? now - TR_PACER_MAX_BURST_NS : 0;
    const uint64_t base = clock->next_allowed_ns > floor_ns ? clock->next_allowed_ns : floor_ns;
    clock->next_allowed_ns = base + slot;
    return clock->next_allowed_ns > now ? clock->next_allowed_ns : 0;
}
