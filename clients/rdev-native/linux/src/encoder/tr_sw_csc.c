#include "tr_capture.h"
#include "tr_sw_abi.h"

#include <string.h>

static inline uint8_t clamp_u8(int v, int lo, int hi) {
    if (v < lo) return (uint8_t)lo;
    if (v > hi) return (uint8_t)hi;
    return (uint8_t)v;
}

static void rgb_channel_offsets(uint32_t drm_format, int *r_off, int *g_off, int *b_off) {
    switch (drm_format) {
        case TR_DRM_FORMAT_ABGR8888:
        case TR_DRM_FORMAT_XBGR8888:
            *r_off = 0; *g_off = 1; *b_off = 2;
            break;
        case TR_DRM_FORMAT_BGRA8888:
        case TR_DRM_FORMAT_BGRX8888:
            *r_off = 1; *g_off = 2; *b_off = 3;
            break;
        case TR_DRM_FORMAT_RGBA8888:
        case TR_DRM_FORMAT_RGBX8888:
            *r_off = 3; *g_off = 2; *b_off = 1;
            break;
        case TR_DRM_FORMAT_ARGB8888:
        case TR_DRM_FORMAT_XRGB8888:
        default:
            *r_off = 2; *g_off = 1; *b_off = 0;
            break;
    }
}

static int convert_nv12_to_i420(const tr_frame_t *frame, uint32_t dw, uint32_t dh,
                                uint8_t *y_plane, uint32_t y_stride,
                                uint8_t *u_plane, uint8_t *v_plane, uint32_t uv_stride) {
    uint32_t sw = frame->width;
    uint32_t sh = frame->height;
    uint32_t uv_min_stride = 2U * ((sw + 1U) >> 1);
    uint32_t min_stride = (sw > uv_min_stride) ? sw : uv_min_stride;
    uint32_t stride = frame->stride ? frame->stride : min_stride;
    if (stride < min_stride) {
        return -1;
    }
    size_t y_src_bytes = (size_t)stride * (size_t)sh;
    size_t uv_src_bytes = (size_t)stride * (size_t)((sh + 1U) >> 1);
    if (frame->shm_size > 0 && frame->shm_size < y_src_bytes + uv_src_bytes) {
        return -1;
    }

    const uint8_t *src_y = frame->shm_data;
    const uint8_t *src_uv = frame->shm_data + y_src_bytes;

    if (sw == dw && sh == dh && !frame->y_invert) {
        for (uint32_t y = 0; y < dh; y++) {
            memcpy(y_plane + (size_t)y * y_stride, src_y + (size_t)y * stride, dw);
        }
        uint32_t uv_h = dh >> 1;
        uint32_t uv_w = dw >> 1;
        for (uint32_t y = 0; y < uv_h; y++) {
            const uint8_t *uv_row = src_uv + (size_t)y * stride;
            uint8_t *du = u_plane + (size_t)y * uv_stride;
            uint8_t *dv = v_plane + (size_t)y * uv_stride;
            for (uint32_t x = 0; x < uv_w; x++) {
                du[x] = uv_row[x * 2U];
                dv[x] = uv_row[x * 2U + 1U];
            }
        }
        return 0;
    }

    for (uint32_t dy = 0; dy < dh; dy++) {
        uint32_t sy = (uint32_t)(((uint64_t)dy * sh) / dh);
        if (sy >= sh) sy = sh - 1U;
        if (frame->y_invert) sy = (sh - 1U) - sy;
        const uint8_t *srow = src_y + (size_t)sy * stride;
        uint8_t *drow = y_plane + (size_t)dy * y_stride;
        for (uint32_t dx = 0; dx < dw; dx++) {
            uint32_t sx = (uint32_t)(((uint64_t)dx * sw) / dw);
            if (sx >= sw) sx = sw - 1U;
            drow[dx] = srow[sx];
        }
    }

    uint32_t dst_uv_h = dh >> 1;
    uint32_t dst_uv_w = dw >> 1;
    uint32_t src_uv_h = (sh + 1U) >> 1;
    uint32_t src_uv_w = (sw + 1U) >> 1;
    for (uint32_t dy = 0; dy < dst_uv_h; dy++) {
        uint32_t sy = (uint32_t)(((uint64_t)dy * src_uv_h) / dst_uv_h);
        if (sy >= src_uv_h) sy = src_uv_h - 1U;
        if (frame->y_invert) sy = (src_uv_h - 1U) - sy;
        const uint8_t *uv_row = src_uv + (size_t)sy * stride;
        uint8_t *du = u_plane + (size_t)dy * uv_stride;
        uint8_t *dv = v_plane + (size_t)dy * uv_stride;
        for (uint32_t dx = 0; dx < dst_uv_w; dx++) {
            uint32_t sx = (uint32_t)(((uint64_t)dx * src_uv_w) / dst_uv_w);
            if (sx >= src_uv_w) sx = src_uv_w - 1U;
            du[dx] = uv_row[sx * 2U];
            dv[dx] = uv_row[sx * 2U + 1U];
        }
    }
    return 0;
}

static int convert_rgb32_to_i420(const tr_frame_t *frame, uint32_t dw, uint32_t dh,
                                 uint8_t *y_plane, uint32_t y_stride,
                                 uint8_t *u_plane, uint8_t *v_plane, uint32_t uv_stride) {
    uint32_t sw = frame->width;
    uint32_t sh = frame->height;
    uint32_t min_stride = sw * 4U;
    uint32_t stride = frame->stride ? frame->stride : min_stride;
    if (stride < min_stride) {
        return -1;
    }
    if (frame->shm_size > 0 && frame->shm_size < (size_t)stride * (size_t)sh) {
        return -1;
    }

    int r_off = 2, g_off = 1, b_off = 0;
    rgb_channel_offsets(frame->drm_format, &r_off, &g_off, &b_off);

    const uint8_t *src = frame->shm_data;
    const bool direct = (sw == dw && sh == dh);

    for (uint32_t dy = 0; dy < dh; dy += 2U) {
        uint32_t sy0 = direct ? dy : (uint32_t)(((uint64_t)dy * sh) / dh);
        uint32_t sy1 = direct ? (dy + 1U) : (uint32_t)(((uint64_t)(dy + 1U) * sh) / dh);
        if (sy0 >= sh) sy0 = sh - 1U;
        if (sy1 >= sh) sy1 = sh - 1U;
        if (frame->y_invert) {
            sy0 = (sh - 1U) - sy0;
            sy1 = (sh - 1U) - sy1;
        }

        const uint8_t *row0 = src + (size_t)sy0 * stride;
        const uint8_t *row1 = src + (size_t)sy1 * stride;
        uint8_t *y0 = y_plane + (size_t)dy * y_stride;
        uint8_t *y1 = y0 + y_stride;
        uint8_t *du = u_plane + (size_t)(dy >> 1) * uv_stride;
        uint8_t *dv = v_plane + (size_t)(dy >> 1) * uv_stride;

        for (uint32_t dx = 0; dx < dw; dx += 2U) {
            uint32_t sx0 = direct ? dx : (uint32_t)(((uint64_t)dx * sw) / dw);
            uint32_t sx1 = direct ? (dx + 1U) : (uint32_t)(((uint64_t)(dx + 1U) * sw) / dw);
            if (sx0 >= sw) sx0 = sw - 1U;
            if (sx1 >= sw) sx1 = sw - 1U;

            const uint8_t *p00 = row0 + (size_t)sx0 * 4U;
            const uint8_t *p01 = row0 + (size_t)sx1 * 4U;
            const uint8_t *p10 = row1 + (size_t)sx0 * 4U;
            const uint8_t *p11 = row1 + (size_t)sx1 * 4U;

            int r00 = p00[r_off], g00 = p00[g_off], b00 = p00[b_off];
            int r01 = p01[r_off], g01 = p01[g_off], b01 = p01[b_off];
            int r10 = p10[r_off], g10 = p10[g_off], b10 = p10[b_off];
            int r11 = p11[r_off], g11 = p11[g_off], b11 = p11[b_off];

            y0[dx]      = clamp_u8(((47 * r00 + 157 * g00 + 16 * b00 + 128) >> 8) + 16, 16, 235);
            y0[dx + 1U] = clamp_u8(((47 * r01 + 157 * g01 + 16 * b01 + 128) >> 8) + 16, 16, 235);
            y1[dx]      = clamp_u8(((47 * r10 + 157 * g10 + 16 * b10 + 128) >> 8) + 16, 16, 235);
            y1[dx + 1U] = clamp_u8(((47 * r11 + 157 * g11 + 16 * b11 + 128) >> 8) + 16, 16, 235);

            int r_avg = (r00 + r01 + r10 + r11 + 2) >> 2;
            int g_avg = (g00 + g01 + g10 + g11 + 2) >> 2;
            int b_avg = (b00 + b01 + b10 + b11 + 2) >> 2;

            du[dx >> 1] = clamp_u8(((-26 * r_avg - 86 * g_avg + 112 * b_avg + 128) >> 8) + 128, 16, 240);
            dv[dx >> 1] = clamp_u8(((112 * r_avg - 102 * g_avg - 10 * b_avg + 128) >> 8) + 128, 16, 240);
        }
    }
    return 0;
}

int tr_sw_frame_to_i420(const tr_frame_t *frame, uint32_t dst_w, uint32_t dst_h,
                        uint8_t *y_plane, uint32_t y_stride,
                        uint8_t *u_plane, uint8_t *v_plane, uint32_t uv_stride) {
    if (!frame || frame->is_dmabuf || !frame->shm_data || frame->width == 0 || frame->height == 0) {
        return -1;
    }
    if (frame->drm_format == TR_DRM_FORMAT_NV12) {
        return convert_nv12_to_i420(frame, dst_w, dst_h, y_plane, y_stride, u_plane, v_plane, uv_stride);
    }
    return convert_rgb32_to_i420(frame, dst_w, dst_h, y_plane, y_stride, u_plane, v_plane, uv_stride);
}
