#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_encoder.h"
#include "encoder/tr_sw_abi.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        abort(); \
    } \
} while (0)

extern void tr_sw_test_set_backend_mask(unsigned int mask);
extern void *tr_sw_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata);
extern int tr_sw_encode(void *ctx, const tr_frame_t *frame, bool force_idr);
extern int tr_sw_set_bitrate(void *ctx, uint32_t bitrate_bps);
extern const char *tr_sw_backend_name(const void *ctx);
extern void tr_sw_destroy(void *ctx);
extern bool tr_sw_supports_hevc(void);
extern bool tr_sw_probe(bool *has_h264, bool *has_hevc, char *vendor_out, size_t vendor_cap);

#define FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define FMT_XRGB8888 FOURCC('X', 'R', '2', '4')
#define FMT_ARGB8888 FOURCC('A', 'R', '2', '4')
#define FMT_ABGR8888 FOURCC('A', 'B', '2', '4')
#define FMT_NV12     FOURCC('N', 'V', '1', '2')

typedef struct {
    int count;
    bool last_is_keyframe;
    bool saw_sps;
    bool saw_pps;
    bool saw_idr;
    bool saw_non_idr;
    bool saw_vui;
    int vui_full_range;
    int vui_primaries;
    int vui_transfer;
    int vui_matrix;
    size_t last_size;
} pkt_capture_t;

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bit;
} bit_reader_t;

static uint32_t br_bits(bit_reader_t *br, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        size_t byte_idx = br->bit >> 3;
        if (byte_idx >= br->len) return v;
        uint32_t b = (br->data[byte_idx] >> (7U - (br->bit & 7U))) & 1U;
        v = (v << 1) | b;
        br->bit++;
    }
    return v;
}

static uint32_t br_ue(bit_reader_t *br) {
    int zeros = 0;
    while (br->bit < br->len * 8U && br_bits(br, 1) == 0) {
        zeros++;
        if (zeros > 31) return 0;
    }
    if (zeros == 0) return 0;
    return ((1U << zeros) - 1U) + br_bits(br, zeros);
}

static int32_t br_se(bit_reader_t *br) {
    uint32_t v = br_ue(br);
    return (v & 1U) ? (int32_t)((v + 1U) >> 1) : -(int32_t)(v >> 1);
}

static void skip_scaling_list(bit_reader_t *br, int size) {
    int last_scale = 8;
    int next_scale = 8;
    for (int j = 0; j < size; j++) {
        if (next_scale != 0) {
            int delta = br_se(br);
            next_scale = (last_scale + delta + 256) % 256;
        }
        last_scale = (next_scale == 0) ? last_scale : next_scale;
    }
}

static void parse_sps_vui(const uint8_t *nal, size_t nal_len, pkt_capture_t *cap) {
    if (nal_len < 4) return;
    uint8_t rbsp[512];
    size_t rlen = 0;
    for (size_t i = 1; i < nal_len && rlen < sizeof(rbsp); i++) {
        if (i + 1 < nal_len && i >= 2 && nal[i] == 0x03 &&
            nal[i - 1] == 0x00 && nal[i - 2] == 0x00) {
            continue;
        }
        rbsp[rlen++] = nal[i];
    }

    bit_reader_t br = { .data = rbsp, .len = rlen, .bit = 0 };
    uint32_t profile_idc = br_bits(&br, 8);
    (void)br_bits(&br, 8); /* constraint flags */
    (void)br_bits(&br, 8); /* level_idc */
    (void)br_ue(&br);      /* seq_parameter_set_id */

    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 ||
        profile_idc == 244 || profile_idc == 44 || profile_idc == 83 ||
        profile_idc == 86 || profile_idc == 118 || profile_idc == 128) {
        uint32_t chroma_fmt = br_ue(&br);
        if (chroma_fmt == 3) (void)br_bits(&br, 1);
        (void)br_ue(&br); /* bit_depth_luma_minus8 */
        (void)br_ue(&br); /* bit_depth_chroma_minus8 */
        (void)br_bits(&br, 1); /* qpprime_y_zero_transform_bypass_flag */
        if (br_bits(&br, 1)) {
            int cnt = (chroma_fmt != 3) ? 8 : 12;
            for (int i = 0; i < cnt; i++) {
                if (br_bits(&br, 1)) {
                    skip_scaling_list(&br, i < 6 ? 16 : 64);
                }
            }
        }
    }

    (void)br_ue(&br); /* log2_max_frame_num_minus4 */
    uint32_t poc_type = br_ue(&br);
    if (poc_type == 0) {
        (void)br_ue(&br);
    } else if (poc_type == 1) {
        (void)br_bits(&br, 1);
        (void)br_se(&br);
        (void)br_se(&br);
        uint32_t n = br_ue(&br);
        for (uint32_t i = 0; i < n; i++) (void)br_se(&br);
    }
    (void)br_ue(&br);      /* max_num_ref_frames */
    (void)br_bits(&br, 1); /* gaps_in_frame_num_value_allowed_flag */
    (void)br_ue(&br);      /* pic_width_in_mbs_minus1 */
    (void)br_ue(&br);      /* pic_height_in_map_units_minus1 */
    uint32_t frame_mbs_only = br_bits(&br, 1);
    if (!frame_mbs_only) (void)br_bits(&br, 1);
    (void)br_bits(&br, 1); /* direct_8x8_inference_flag */
    if (br_bits(&br, 1)) { /* frame_cropping_flag */
        (void)br_ue(&br);
        (void)br_ue(&br);
        (void)br_ue(&br);
        (void)br_ue(&br);
    }

    if (br_bits(&br, 1)) { /* vui_parameters_present_flag */
        if (br_bits(&br, 1)) { /* aspect_ratio_info_present_flag */
            uint32_t ar_idc = br_bits(&br, 8);
            if (ar_idc == 255) (void)br_bits(&br, 32);
        }
        if (br_bits(&br, 1)) (void)br_bits(&br, 1); /* overscan */
        if (br_bits(&br, 1)) { /* video_signal_type_present_flag */
            (void)br_bits(&br, 3); /* video_format */
            cap->vui_full_range = (int)br_bits(&br, 1);
            if (br_bits(&br, 1)) { /* colour_description_present_flag */
                cap->vui_primaries = (int)br_bits(&br, 8);
                cap->vui_transfer = (int)br_bits(&br, 8);
                cap->vui_matrix = (int)br_bits(&br, 8);
                cap->saw_vui = true;
            }
        }
    }
}

static size_t find_start_code(const uint8_t *buf, size_t len, size_t pos, size_t *sc_len) {
    for (size_t i = pos; i + 3 <= len; i++) {
        if (buf[i] == 0x00 && buf[i + 1] == 0x00) {
            if (buf[i + 2] == 0x01) {
                *sc_len = 3;
                return i;
            }
            if (i + 3 < len && buf[i + 2] == 0x00 && buf[i + 3] == 0x01) {
                *sc_len = 4;
                return i;
            }
        }
    }
    return len;
}

static void on_packet(const tr_encoded_pkt_t *pkt, void *userdata) {
    pkt_capture_t *cap = (pkt_capture_t *)userdata;
    CHECK(pkt && pkt->data && pkt->size > 4);

    cap->count++;
    cap->last_is_keyframe = pkt->is_keyframe;
    cap->last_size = pkt->size;
    cap->saw_sps = false;
    cap->saw_pps = false;
    cap->saw_idr = false;
    cap->saw_non_idr = false;

    size_t sc_len = 0;
    size_t pos = find_start_code(pkt->data, pkt->size, 0, &sc_len);
    CHECK(pos == 0);

    while (pos < pkt->size) {
        size_t nal_start = pos + sc_len;
        size_t next_sc = 0;
        size_t next_pos = find_start_code(pkt->data, pkt->size, nal_start, &next_sc);
        CHECK(nal_start < next_pos);

        uint8_t nal_type = pkt->data[nal_start] & 0x1FU;
        if (nal_type == 7) {
            cap->saw_sps = true;
            parse_sps_vui(pkt->data + nal_start, next_pos - nal_start, cap);
        } else if (nal_type == 8) {
            cap->saw_pps = true;
        } else if (nal_type == 5) {
            cap->saw_idr = true;
        } else if (nal_type == 1) {
            cap->saw_non_idr = true;
        }

        pos = next_pos;
        sc_len = next_sc;
    }
}

static void fill_rgb32_pattern(uint8_t *buf, uint32_t w, uint32_t h, uint32_t seed) {
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = buf + (size_t)y * w * 4U;
        for (uint32_t x = 0; x < w; x++) {
            row[x * 4U + 0] = (uint8_t)((x + seed * 7U) & 0xFFU);
            row[x * 4U + 1] = (uint8_t)((y + seed * 13U) & 0xFFU);
            row[x * 4U + 2] = (uint8_t)(((x ^ y) + seed * 19U) & 0xFFU);
            row[x * 4U + 3] = 0xFFU;
        }
    }
}

static void fill_nv12_pattern(uint8_t *buf, uint32_t w, uint32_t h, uint32_t seed) {
    size_t y_size = (size_t)w * h;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            buf[(size_t)y * w + x] = (uint8_t)(16U + ((x + y + seed * 11U) % 219U));
        }
    }
    uint8_t *uv = buf + y_size;
    for (uint32_t y = 0; y < h / 2U; y++) {
        for (uint32_t x = 0; x < w; x += 2U) {
            uv[(size_t)y * w + x] = (uint8_t)(64U + ((x + seed * 5U) & 0x7FU));
            uv[(size_t)y * w + x + 1U] = (uint8_t)(64U + ((y + seed * 9U) & 0x7FU));
        }
    }
}

static void test_roundtrip_backend(unsigned int mask, const char *expected_vendor,
                                   const char *expected_bname) {
    tr_sw_test_set_backend_mask(mask);

    bool has_h264 = false;
    bool has_hevc = false;
    char vendor[64] = {0};
    if (!tr_sw_probe(&has_h264, &has_hevc, vendor, sizeof(vendor))) {
        printf("[skip] %s not installed on this host\n", expected_vendor);
        return;
    }

    CHECK(has_h264 == true);
    CHECK(has_hevc == false);
    CHECK(strcmp(vendor, expected_vendor) == 0);
    CHECK(tr_sw_supports_hevc() == false);

    tr_encoder_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.codec = TR_CODEC_HEVC;
    cfg.width = 640;
    cfg.height = 360;
    cfg.fps = 30;
    cfg.bitrate_bps = 1500000;
    CHECK(tr_sw_create(&cfg, on_packet, NULL) == NULL);

    pkt_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    cfg.codec = TR_CODEC_H264;
    cfg.h264_profile_idc = 100;
    void *enc = tr_sw_create(&cfg, on_packet, &cap);
    CHECK(enc != NULL);
    CHECK(strcmp(tr_sw_backend_name(enc), expected_bname) == 0);

    /* DMA-BUF frame must fail cleanly to trigger SHM fallback */
    tr_frame_t dmabuf_frame;
    memset(&dmabuf_frame, 0, sizeof(dmabuf_frame));
    dmabuf_frame.width = 640;
    dmabuf_frame.height = 360;
    dmabuf_frame.is_dmabuf = true;
    dmabuf_frame.dmabuf_fd = -1;
    CHECK(tr_sw_encode(enc, &dmabuf_frame, true) != 0);

    uint8_t *rgb = (uint8_t *)malloc(640U * 360U * 4U);
    uint8_t *nv12 = (uint8_t *)malloc(640U * 360U * 3U / 2U);
    uint8_t *small_rgb = (uint8_t *)malloc(320U * 180U * 4U);
    CHECK(rgb && nv12 && small_rgb);

    /* Frame 0: XRGB8888 (BGRx) IDR */
    fill_rgb32_pattern(rgb, 640, 360, 1);
    tr_frame_t f;
    memset(&f, 0, sizeof(f));
    f.width = 640;
    f.height = 360;
    f.stride = 640 * 4;
    f.drm_format = FMT_XRGB8888;
    f.shm_data = rgb;
    f.shm_size = 640U * 360U * 4U;
    f.pts_us = 100000;
    CHECK(tr_sw_encode(enc, &f, true) == 0);
    CHECK(cap.count == 1);
    CHECK(cap.last_is_keyframe == true);
    CHECK(cap.saw_sps && cap.saw_pps && cap.saw_idr);
    CHECK(cap.saw_vui);
    CHECK(cap.vui_full_range == 0);
    CHECK(cap.vui_primaries == 1);
    CHECK(cap.vui_transfer == 13);
    CHECK(cap.vui_matrix == 1);

    /* Frame 1: ABGR8888 (RGBA) P-frame */
    fill_rgb32_pattern(rgb, 640, 360, 2);
    f.drm_format = FMT_ABGR8888;
    f.pts_us = 133333;
    CHECK(tr_sw_encode(enc, &f, false) == 0);
    CHECK(cap.count == 2);
    CHECK(cap.last_is_keyframe == false);
    CHECK(cap.saw_non_idr && !cap.saw_idr);

    /* Frame 2: ARGB8888 (BGRA) y_invert P-frame */
    fill_rgb32_pattern(rgb, 640, 360, 3);
    f.drm_format = FMT_ARGB8888;
    f.y_invert = true;
    f.pts_us = 166666;
    CHECK(tr_sw_encode(enc, &f, false) == 0);
    CHECK(cap.count == 3);
    CHECK(cap.saw_non_idr);

    /* Frame 3: NV12 P-frame */
    fill_nv12_pattern(nv12, 640, 360, 4);
    f.drm_format = FMT_NV12;
    f.stride = 640;
    f.shm_data = nv12;
    f.shm_size = 640U * 360U * 3U / 2U;
    f.y_invert = false;
    f.pts_us = 200000;
    CHECK(tr_sw_encode(enc, &f, false) == 0);
    CHECK(cap.count == 4);
    CHECK(cap.saw_non_idr);

    /* Frame 4: Scaled input (320x180 -> 640x360) */
    fill_rgb32_pattern(small_rgb, 320, 180, 5);
    f.width = 320;
    f.height = 180;
    f.stride = 320 * 4;
    f.drm_format = FMT_XRGB8888;
    f.shm_data = small_rgb;
    f.shm_size = 320U * 180U * 4U;
    f.pts_us = 233333;
    CHECK(tr_sw_encode(enc, &f, false) == 0);
    CHECK(cap.count == 5);
    CHECK(cap.saw_non_idr);

    /* Dynamic bitrate update + forced IDR */
    CHECK(tr_sw_set_bitrate(enc, 800000) == 0);
    CHECK(tr_sw_set_bitrate(enc, 3000000) == 0);
    fill_rgb32_pattern(rgb, 640, 360, 6);
    f.width = 640;
    f.height = 360;
    f.stride = 640 * 4;
    f.shm_data = rgb;
    f.shm_size = 640U * 360U * 4U;
    f.pts_us = 266666;
    CHECK(tr_sw_encode(enc, &f, true) == 0);
    CHECK(cap.count == 6);
    CHECK(cap.last_is_keyframe == true);
    CHECK(cap.saw_idr);

    tr_sw_destroy(enc);

    /* Resolution change: recreate at 1280x720 @ 60fps */
    uint8_t *hd_rgb = (uint8_t *)malloc(1280U * 720U * 4U);
    CHECK(hd_rgb != NULL);
    fill_rgb32_pattern(hd_rgb, 1280, 720, 7);

    memset(&cap, 0, sizeof(cap));
    cfg.width = 1280;
    cfg.height = 720;
    cfg.fps = 60;
    cfg.bitrate_bps = 4000000;
    enc = tr_sw_create(&cfg, on_packet, &cap);
    CHECK(enc != NULL);

    f.width = 1280;
    f.height = 720;
    f.stride = 1280 * 4;
    f.drm_format = FMT_XRGB8888;
    f.shm_data = hd_rgb;
    f.shm_size = 1280U * 720U * 4U;
    f.pts_us = 300000;
    CHECK(tr_sw_encode(enc, &f, true) == 0);
    CHECK(cap.count == 1 && cap.last_is_keyframe && cap.saw_sps && cap.saw_pps && cap.saw_idr);

    fill_rgb32_pattern(hd_rgb, 1280, 720, 8);
    f.pts_us = 316666;
    CHECK(tr_sw_encode(enc, &f, false) == 0);
    CHECK(cap.count == 2 && !cap.last_is_keyframe && cap.saw_non_idr);

    tr_sw_destroy(enc);
    free(hd_rgb);
    free(small_rgb);
    free(nv12);
    free(rgb);
    printf("[pass] %s (%s): SPS/PPS/IDR + P-frames + VUI(1/13/1 tv) + bitrate + resize OK\n",
           expected_vendor, expected_bname);
}

static void test_openh264_bs_abi_layouts(void) {
    if (sizeof(void *) == 8U) {
        CHECK(sizeof(tr_wels_layer_bs_v23_t) == 40U);
        CHECK(sizeof(tr_wels_layer_bs_v24_t) == 56U);
    }
    CHECK(tr_wels_version_has_psnr(2U, 1U) == false);
    CHECK(tr_wels_version_has_psnr(2U, 4U) == false);
    CHECK(tr_wels_version_has_psnr(2U, 5U) == false);
    CHECK(tr_wels_version_has_psnr(2U, 6U) == true);
    CHECK(tr_wels_version_has_psnr(2U, 7U) == true);
    CHECK(tr_wels_version_has_psnr(3U, 0U) == true);

    tr_wels_frame_bs_buf_t bs;
    memset(&bs, 0, sizeof(bs));
    bs.v23.iLayerNum = 2;
    bs.v23.sLayerInfo[0].iNalCount = 2;
    bs.v23.sLayerInfo[1].iNalCount = 1;
    bs.v23.eFrameType = TR_WELS_FRAME_IDR;
    CHECK(bs.v23.eFrameType == TR_WELS_FRAME_IDR);
    CHECK(bs.v23.sLayerInfo[1].iNalCount == 1);

    memset(&bs, 0, sizeof(bs));
    bs.v24.iLayerNum = 2;
    bs.v24.sLayerInfo[0].iNalCount = 2;
    bs.v24.sLayerInfo[1].iNalCount = 1;
    bs.v24.eFrameType = TR_WELS_FRAME_IDR;
    CHECK(bs.v24.eFrameType == TR_WELS_FRAME_IDR);
    CHECK(bs.v24.sLayerInfo[1].iNalCount == 1);
}

static void test_nv12_odd_dims_bounds(void) {
    uint8_t y_dst[16 * 2];
    uint8_t u_dst[16];
    uint8_t v_dst[16];

    /* Odd 3x2 NV12 with odd stride=3 must be rejected cleanly */
    uint8_t *bad_nv12 = (uint8_t *)malloc(9U);
    CHECK(bad_nv12 != NULL);
    memset(bad_nv12, 0x80, 9U);
    tr_frame_t f;
    memset(&f, 0, sizeof(f));
    f.width = 3;
    f.height = 2;
    f.stride = 3;
    f.drm_format = FMT_NV12;
    f.shm_data = bad_nv12;
    f.shm_size = 9U;
    CHECK(tr_sw_frame_to_i420(&f, 4, 2, y_dst, 16, u_dst, v_dst, 16) != 0);
    free(bad_nv12);

    /* Odd 3x2 NV12 with valid chroma stride=4 (12 bytes) succeeds cleanly */
    uint8_t *ok_nv12 = (uint8_t *)malloc(12U);
    CHECK(ok_nv12 != NULL);
    for (size_t i = 0; i < 8U; i++) ok_nv12[i] = 100U;
    ok_nv12[8] = 60U; ok_nv12[9] = 180U;
    ok_nv12[10] = 70U; ok_nv12[11] = 190U;
    f.stride = 4;
    f.shm_data = ok_nv12;
    f.shm_size = 11U;
    CHECK(tr_sw_frame_to_i420(&f, 4, 2, y_dst, 16, u_dst, v_dst, 16) != 0);
    f.shm_size = 12U;
    CHECK(tr_sw_frame_to_i420(&f, 4, 2, y_dst, 16, u_dst, v_dst, 16) == 0);
    CHECK(y_dst[0] == 100U && u_dst[0] == 60U && v_dst[0] == 180U);
    CHECK(u_dst[1] == 70U && v_dst[1] == 190U);
    free(ok_nv12);

    /* RGB32 with undersized explicit stride must be rejected */
    uint8_t *bad_rgb = (uint8_t *)malloc(16U);
    CHECK(bad_rgb != NULL);
    memset(bad_rgb, 0, 16U);
    f.width = 4;
    f.height = 2;
    f.stride = 12;
    f.drm_format = FMT_XRGB8888;
    f.shm_data = bad_rgb;
    f.shm_size = 16U;
    CHECK(tr_sw_frame_to_i420(&f, 4, 2, y_dst, 16, u_dst, v_dst, 16) != 0);
    free(bad_rgb);
}

int main(void) {
    test_openh264_bs_abi_layouts();
    test_nv12_odd_dims_bounds();

    /* 1. Neither backend available -> probe reports none, create returns NULL */
    tr_sw_test_set_backend_mask(0U);
    bool has_h264 = true;
    bool has_hevc = true;
    char vendor[64] = {0};
    CHECK(tr_sw_probe(&has_h264, &has_hevc, vendor, sizeof(vendor)) == false);
    CHECK(has_h264 == false);
    CHECK(has_hevc == false);

    tr_encoder_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.codec = TR_CODEC_H264;
    cfg.width = 640;
    cfg.height = 360;
    cfg.fps = 30;
    cfg.bitrate_bps = 1500000;
    pkt_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    CHECK(tr_sw_create(&cfg, on_packet, &cap) == NULL);

    /* 2. Full round-trip on libx264 and libopenh264 */
    test_roundtrip_backend(1U, "x264", "sw_x264");
    test_roundtrip_backend(2U, "openh264", "sw_openh264");

    /* 3. Default priority selects libx264 first when both are installed */
    tr_sw_test_set_backend_mask(3U);
    has_h264 = false;
    has_hevc = true;
    vendor[0] = '\0';
    CHECK(tr_sw_probe(&has_h264, &has_hevc, vendor, sizeof(vendor)) == true);
    CHECK(has_h264 == true);
    CHECK(has_hevc == false);

    printf("test_encoder_sw: ALL PASSED (default vendor=%s)\n", vendor);
    return 0;
}
