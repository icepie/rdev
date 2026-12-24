#pragma once

#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    int block_size;
    int64_t max_blocks_per_frame;
    int64_t max_blocks_per_second;
    uint32_t max_dimension;
} tr_capture_limits_t;

static inline bool tr_capture_fit_is_valid_hevc_level(int level) {
    switch (level) {
        case 90:
        case 93:
        case 120:
        case 123:
        case 150:
        case 153:
        case 156:
        case 180:
        case 183:
        case 186:
            return true;
        default:
            return false;
    }
}

static inline int tr_capture_fit_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static inline tr_capture_limits_t tr_capture_fit_resolve_h264(const char *profile_level_id) {
    static const struct {
        int level_idc;
        tr_capture_limits_t limits;
    } k_h264_levels[] = {
        {0x1e, {16, 1620,  40500,   1808u}},
        {0x1f, {16, 3600,  108000,  2704u}},
        {0x20, {16, 5120,  216000,  3232u}},
        {0x28, {16, 8192,  245760,  4096u}},
        {0x29, {16, 8192,  245760,  4096u}},
        {0x2a, {16, 8704,  522240,  4096u}},
        {0x32, {16, 22080, 589824,  4096u}},
        {0x33, {16, 36864, 983040,  4096u}},
        {0x34, {16, 36864, 2073600, 4096u}},
    };
    const tr_capture_limits_t k_default = {16, 22080, 589824, 4096u};

    if (!profile_level_id || strlen(profile_level_id) != 6) {
        return k_default;
    }
    int hi = tr_capture_fit_hex_nibble(profile_level_id[4]);
    int lo = tr_capture_fit_hex_nibble(profile_level_id[5]);
    if (hi < 0 || lo < 0) {
        return k_default;
    }
    int level_idc = (hi << 4) | lo;
    const tr_capture_limits_t *matched = NULL;
    for (size_t i = 0; i < sizeof(k_h264_levels) / sizeof(k_h264_levels[0]); ++i) {
        if (k_h264_levels[i].level_idc == level_idc) {
            return k_h264_levels[i].limits;
        }
        if (k_h264_levels[i].level_idc <= level_idc) {
            matched = &k_h264_levels[i].limits;
        }
    }
    return matched ? *matched : k_h264_levels[0].limits;
}

static inline tr_capture_limits_t tr_capture_fit_resolve_hevc(const char *fmtp,
                                                              int verified_client_level) {
    static const struct {
        int level_id;
        tr_capture_limits_t limits;
    } k_hevc_levels[] = {
        {90,  {1, 552960,   16588800,     2102u}},
        {93,  {1, 983040,   33177600,     2804u}},
        {120, {1, 2228224,  66846720,     4222u}},
        {123, {1, 2228224,  133693440,    4222u}},
        {150, {1, 8912896,  267386880,    8192u}},
        {153, {1, 8912896,  534773760,    8192u}},
        {156, {1, 8912896,  1069547520,   8192u}},
        {180, {1, 35651584, 1069547520,   8192u}},
        {183, {1, 35651584, 2139095040,   8192u}},
        {186, {1, 35651584, 4278190080LL, 8192u}},
    };
    const tr_capture_limits_t k_default = {1, 8912896, 534773760, 8192u};

    int level_id = 0;
    int max_recv_level_id = 0;
    if (fmtp) {
        const char *p = fmtp;
        while (*p) {
            const char *semi = strchr(p, ';');
            size_t len = semi ? (size_t)(semi - p) : strlen(p);
            const char *eq = (const char *)memchr(p, '=', len);
            if (eq) {
                const char *ks = p;
                const char *ke = eq;
                while (ks < ke && isspace((unsigned char)*ks)) ks++;
                while (ke > ks && isspace((unsigned char)ke[-1])) ke--;

                const char *vs = eq + 1;
                const char *ve = p + len;
                while (vs < ve && isspace((unsigned char)*vs)) vs++;
                while (ve > vs && isspace((unsigned char)ve[-1])) ve--;

                int val = 0;
                bool valid_num = (vs < ve);
                for (const char *c = vs; c < ve; ++c) {
                    if (*c < '0' || *c > '9' || val > 100000) {
                        valid_num = false;
                        break;
                    }
                    val = val * 10 + (*c - '0');
                }
                if (valid_num && val > 0) {
                    size_t klen = (size_t)(ke - ks);
                    if (klen == 17 && strncasecmp(ks, "max-recv-level-id", 17) == 0) {
                        max_recv_level_id = val;
                    } else if (klen == 8 && strncasecmp(ks, "level-id", 8) == 0) {
                        level_id = val;
                    }
                }
            }
            if (!semi) break;
            p = semi + 1;
        }
    }

    int sdp_level = max_recv_level_id > 0 ? max_recv_level_id : level_id;
    int verified = tr_capture_fit_is_valid_hevc_level(verified_client_level) ? verified_client_level : 0;
    int effective = sdp_level > verified ? sdp_level : verified;
    if (effective <= 0) {
        return k_default;
    }

    const tr_capture_limits_t *matched = NULL;
    for (size_t i = 0; i < sizeof(k_hevc_levels) / sizeof(k_hevc_levels[0]); ++i) {
        if (k_hevc_levels[i].level_id <= effective) {
            matched = &k_hevc_levels[i].limits;
        }
    }
    return matched ? *matched : k_hevc_levels[0].limits;
}

static inline uint32_t tr_capture_fit_gcd(uint32_t a, uint32_t b) {
    while (b != 0u) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a ? a : 1u;
}

static inline bool tr_capture_fit_check(uint32_t w, uint32_t h,
                                        uint32_t max_w, uint32_t max_h,
                                        int block_size, int64_t budget) {
    if (w > max_w || h > max_h) return false;
    int64_t bw = ((int64_t)w + block_size - 1) / block_size;
    int64_t bh = ((int64_t)h + block_size - 1) / block_size;
    return bw * bh <= budget;
}

static inline void tr_capture_fit_size(uint32_t width, uint32_t height, int fps,
                                       const tr_capture_limits_t *limits,
                                       uint32_t max_capture_w, uint32_t max_capture_h,
                                       uint32_t *out_w, uint32_t *out_h) {
    uint32_t src_w = (width / 2u) * 2u;
    uint32_t src_h = (height / 2u) * 2u;
    if (src_w < 2u) src_w = 2u;
    if (src_h < 2u) src_h = 2u;

    int safe_fps = fps > 0 ? fps : 1;
    int block_size = (limits && limits->block_size > 0) ? limits->block_size : 16;

    uint32_t max_w = (limits && limits->max_dimension > 0u) ? limits->max_dimension : UINT32_MAX;
    uint32_t max_h = (limits && limits->max_dimension > 0u) ? limits->max_dimension : UINT32_MAX;
    if (max_capture_w > 0u) {
        uint32_t cap = (max_capture_w / 2u) * 2u;
        if (cap < 2u) cap = 2u;
        if (cap < max_w) max_w = cap;
    }
    if (max_capture_h > 0u) {
        uint32_t cap = (max_capture_h / 2u) * 2u;
        if (cap < 2u) cap = 2u;
        if (cap < max_h) max_h = cap;
    }

    int64_t max_frame = limits ? limits->max_blocks_per_frame : 22080;
    int64_t max_sec = limits ? (limits->max_blocks_per_second / safe_fps) : (589824 / safe_fps);
    int64_t budget = max_frame < max_sec ? max_frame : max_sec;
    if (budget < 1) budget = 1;

    if (tr_capture_fit_check(src_w, src_h, max_w, max_h, block_size, budget)) {
        *out_w = src_w;
        *out_h = src_h;
        return;
    }

    double low = 0.0;
    double high = 1.0;
    for (int i = 0; i < 50; ++i) {
        double scale = (low + high) * 0.5;
        uint32_t w = ((uint32_t)((double)src_w * scale) / 2u) * 2u;
        uint32_t h = ((uint32_t)((double)src_h * scale) / 2u) * 2u;
        if (w < 2u) w = 2u;
        if (h < 2u) h = 2u;
        if (tr_capture_fit_check(w, h, max_w, max_h, block_size, budget)) {
            low = scale;
        } else {
            high = scale;
        }
    }

    uint32_t w = ((uint32_t)((double)src_w * low) / 2u) * 2u;
    uint32_t h = ((uint32_t)((double)src_h * low) / 2u) * 2u;
    if (w < 2u) w = 2u;
    if (h < 2u) h = 2u;

    uint32_t g = tr_capture_fit_gcd(src_w, src_h);
    uint32_t unit_w = (src_w / g) * 2u;
    uint32_t unit_h = (src_h / g) * 2u;
    uint32_t units_w = w / unit_w;
    uint32_t units_h = h / unit_h;
    uint32_t units = units_w < units_h ? units_w : units_h;
    if (units > 0u &&
        (uint64_t)unit_w * units * 20u >= (uint64_t)w * 19u &&
        tr_capture_fit_check(unit_w * units, unit_h * units, max_w, max_h, block_size, budget)) {
        *out_w = unit_w * units;
        *out_h = unit_h * units;
        return;
    }

    *out_w = w;
    *out_h = h;
}
