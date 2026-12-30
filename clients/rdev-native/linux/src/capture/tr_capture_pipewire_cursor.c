#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_pipewire.h"

#include <stdlib.h>
#include <string.h>

#ifdef TAILREMOTE_HAS_PIPEWIRE
#include <spa/buffer/buffer.h>
#include <spa/buffer/meta.h>
#if defined(__has_include)
#if __has_include(<spa/param/buffers.h>)
#include <spa/param/buffers.h>
#endif
#endif
#include <spa/param/param.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>

#ifndef SPA_POD_PROP_FLAG_MANDATORY
#define SPA_POD_PROP_FLAG_MANDATORY (1u << 3)
#endif
#ifndef SPA_POD_PROP_FLAG_DONT_FIXATE
#define SPA_POD_PROP_FLAG_DONT_FIXATE (1u << 4)
#endif

static const struct spa_pod *add_shm_format_pod(struct spa_pod_builder *b,
                                                bool fixed_size,
                                                const struct spa_rectangle *def_size,
                                                const struct spa_rectangle *min_size,
                                                const struct spa_rectangle *max_size,
                                                const struct spa_fraction *def_fps,
                                                const struct spa_fraction *min_fps,
                                                const struct spa_fraction *max_fps) {
    struct spa_pod_frame f;
    spa_pod_builder_push_object(b, &f, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(b,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(
            5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
            SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
        0);
    if (fixed_size) {
        spa_pod_builder_add(b,
            SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(def_size),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(def_fps, min_fps, max_fps),
            SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(def_fps, min_fps, max_fps),
            0);
    } else {
        spa_pod_builder_add(b,
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(def_size, min_size, max_size),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(def_fps, min_fps, max_fps),
            0);
    }
    return spa_pod_builder_pop(b, &f);
}

uint32_t tr_pw_build_enum_format_params(struct spa_pod_builder *b,
                                        const struct spa_pod *params[4],
                                        uint32_t target_fps,
                                        bool offer_dmabuf,
                                        bool fixated_mod,
                                        uint64_t mod,
                                        enum spa_video_format fix_fmt,
                                        const struct spa_rectangle *fix_size,
                                        const struct spa_fraction *fix_fps,
                                        uint32_t req_w,
                                        uint32_t req_h) {
    bool has_req = (req_w > 0u && req_h > 0u);
    struct spa_rectangle def_size = has_req ? SPA_RECTANGLE(req_w, req_h) : SPA_RECTANGLE(1920, 1080);
    struct spa_rectangle min_size = SPA_RECTANGLE(1, 1);
    struct spa_rectangle max_size = SPA_RECTANGLE(16384, 16384);
    struct spa_fraction def_fps   = SPA_FRACTION(target_fps, 1);
    struct spa_fraction min_fps   = SPA_FRACTION(0, 1);
    struct spa_fraction max_fps   = SPA_FRACTION(target_fps > 60u ? target_fps : 60u, 1);
    uint32_t n_params = 0u;

    if (offer_dmabuf) {
        struct spa_pod_frame f[2];
        spa_pod_builder_push_object(b, &f[0], SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(b,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            0);
        if (fixated_mod) {
            spa_pod_builder_add(b, SPA_FORMAT_VIDEO_format, SPA_POD_Id(fix_fmt), 0);
            spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
            spa_pod_builder_long(b, (int64_t)mod);
            if (fix_size && fix_size->width > 0u && fix_size->height > 0u) {
                spa_pod_builder_add(b, SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(fix_size), 0);
            } else if (has_req) {
                spa_pod_builder_add(b, SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&def_size), 0);
            } else {
                spa_pod_builder_add(b, SPA_FORMAT_VIDEO_size,
                    SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size), 0);
            }
            if (fix_fps && fix_fps->denom > 0u) {
                spa_pod_builder_add(b, SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(fix_fps), 0);
            } else {
                spa_pod_builder_add(b, SPA_FORMAT_VIDEO_framerate,
                    SPA_POD_CHOICE_RANGE_Fraction(&def_fps, &min_fps, &max_fps), 0);
            }
            if (has_req) {
                spa_pod_builder_add(b, SPA_FORMAT_VIDEO_maxFramerate,
                    SPA_POD_CHOICE_RANGE_Fraction(&def_fps, &min_fps, &max_fps), 0);
            }
        } else {
            spa_pod_builder_add(b,
                SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(
                    5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                    SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
                0);
            spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_modifier,
                                 SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
            spa_pod_builder_push_choice(b, &f[1], SPA_CHOICE_Enum, 0);
            spa_pod_builder_long(b, (int64_t)TR_DRM_FORMAT_MOD_LINEAR);
            spa_pod_builder_long(b, (int64_t)TR_DRM_FORMAT_MOD_LINEAR);
            spa_pod_builder_long(b, (int64_t)TR_DRM_FORMAT_MOD_INVALID);
            spa_pod_builder_pop(b, &f[1]);
            if (has_req) {
                spa_pod_builder_add(b,
                    SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&def_size),
                    SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&def_fps, &min_fps, &max_fps),
                    SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&def_fps, &min_fps, &max_fps),
                    0);
            } else {
                spa_pod_builder_add(b,
                    SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
                    SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&def_fps, &min_fps, &max_fps),
                    0);
            }
        }
        params[n_params++] = spa_pod_builder_pop(b, &f[0]);
    }

    if (has_req && (!offer_dmabuf || !fixated_mod)) {
        params[n_params++] = add_shm_format_pod(
            b, true, &def_size, &min_size, &max_size, &def_fps, &min_fps, &max_fps);
    }
    params[n_params++] = add_shm_format_pod(
        b, false, &def_size, &min_size, &max_size, &def_fps, &min_fps, &max_fps);
    return n_params;
}

uint32_t tr_pw_build_buffer_meta_params(struct spa_pod_builder *b,
                                        const struct spa_pod **out,
                                        bool allow_dmabuf) {
    uint32_t data_types = (1u << SPA_DATA_MemFd) | (1u << SPA_DATA_MemPtr);
    if (allow_dmabuf) {
        data_types |= (1u << SPA_DATA_DmaBuf);
    }
    out[0] = spa_pod_builder_add_object(
        b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((int32_t)data_types));
    out[1] = spa_pod_builder_add_object(
        b,
        SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor),
        SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int(
            (int32_t)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 64 * 64 * 4),
            (int32_t)sizeof(struct spa_meta_cursor),
            (int32_t)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 512 * 512 * 4)));
    return 2u;
}

void tr_pw_update_cursor_meta(tr_pw_cursor_state_t *cs,
                              struct spa_buffer *buf,
                              int32_t *out_x,
                              int32_t *out_y,
                              bool *out_has_pos) {
    struct spa_meta *meta = spa_buffer_find_meta(buf, SPA_META_Cursor);
    if (!meta || !meta->data || meta->size < sizeof(struct spa_meta_cursor)) {
        return;
    }
    const struct spa_meta_cursor *mc = (const struct spa_meta_cursor *)meta->data;
    bool has_bitmap_hdr = false;
    uint32_t spa_bitmap_fmt = 0u;
    uint32_t bmp_w = 0u;
    uint32_t bmp_h = 0u;
    uint32_t bmp_stride = 0u;
    uint32_t bmp_offset = 0u;
    const uint8_t *px = NULL;
    size_t px_avail = 0u;

    if (mc->bitmap_offset >= sizeof(struct spa_meta_cursor) &&
        mc->bitmap_offset + sizeof(struct spa_meta_bitmap) <= meta->size) {
        const struct spa_meta_bitmap *mb =
            (const struct spa_meta_bitmap *)((const uint8_t *)mc + mc->bitmap_offset);
        has_bitmap_hdr = true;
        spa_bitmap_fmt = mb->format;
        bmp_w = mb->size.width;
        bmp_h = mb->size.height;
        bmp_stride = mb->stride > 0 ? (uint32_t)mb->stride : 0u;
        bmp_offset = mb->offset;
        size_t data_off = (size_t)mc->bitmap_offset + (size_t)mb->offset;
        if (mb->offset >= sizeof(struct spa_meta_bitmap) && data_off < meta->size) {
            px = (const uint8_t *)mc + data_off;
            px_avail = meta->size - data_off;
        }
    }

    tr_pw_cursor_state_handle_meta(
        cs, mc->id, mc->position.x, mc->position.y,
        has_bitmap_hdr, spa_bitmap_fmt, bmp_w, bmp_h, bmp_stride, bmp_offset,
        mc->hotspot.x, mc->hotspot.y, px, px_avail,
        out_x, out_y, out_has_pos);
}
#endif

uint32_t tr_pw_spa_format_to_drm(uint32_t spa_video_format) {
    switch (spa_video_format) {
        case TR_PW_SPA_FMT_BGRX:
            return TR_DRM_FORMAT_XRGB8888;
        case TR_PW_SPA_FMT_BGRA:
            return TR_DRM_FORMAT_ARGB8888;
        case TR_PW_SPA_FMT_RGBX:
            return TR_DRM_FORMAT_XBGR8888;
        case TR_PW_SPA_FMT_RGBA:
            return TR_DRM_FORMAT_ABGR8888;
        default:
            return 0u;
    }
}

uint64_t tr_pw_select_dmabuf_modifier(const uint64_t *mods, size_t count) {
    if (!mods || count == 0u) {
        return TR_DRM_FORMAT_MOD_INVALID;
    }
    uint64_t first_valid = TR_DRM_FORMAT_MOD_INVALID;
    for (size_t i = 0; i < count; i++) {
        if (mods[i] == TR_DRM_FORMAT_MOD_LINEAR) {
            return TR_DRM_FORMAT_MOD_LINEAR;
        }
        if (mods[i] != TR_DRM_FORMAT_MOD_INVALID && first_valid == TR_DRM_FORMAT_MOD_INVALID) {
            first_valid = mods[i];
        }
    }
    return first_valid;
}

bool tr_pw_calc_frame_layout(uint32_t drm_format,
                             uint32_t width,
                             uint32_t height,
                             uint32_t chunk_stride,
                             uint32_t chunk_offset,
                             uint32_t chunk_size,
                             size_t data_max_size,
                             uint32_t *out_stride,
                             size_t *out_min_size) {
    if (drm_format == 0u || width == 0u || height == 0u ||
        width > 16384u || height > 16384u) {
        return false;
    }

    if (drm_format != TR_DRM_FORMAT_XRGB8888 &&
        drm_format != TR_DRM_FORMAT_ARGB8888 &&
        drm_format != TR_DRM_FORMAT_XBGR8888 &&
        drm_format != TR_DRM_FORMAT_ABGR8888) {
        return false;
    }

    uint32_t min_stride = width * 4u;
    uint32_t stride = (chunk_stride > 0u) ? chunk_stride : min_stride;
    if (stride < min_stride) {
        return false;
    }
    size_t min_size = (size_t)stride * (size_t)height;
    if (out_stride) *out_stride = stride;
    if (out_min_size) *out_min_size = min_size;

    if (chunk_size < min_size) {
        return false;
    }
    if (data_max_size > 0u) {
        if ((size_t)chunk_offset > data_max_size ||
            (size_t)chunk_size > data_max_size - (size_t)chunk_offset) {
            return false;
        }
    }
    return true;
}

void tr_pw_cursor_state_init(tr_pw_cursor_state_t *cs, bool show_cursor) {
    if (!cs) return;
    memset(cs, 0, sizeof(*cs));
    cs->show_cursor = show_cursor;
}

void tr_pw_cursor_state_destroy(tr_pw_cursor_state_t *cs) {
    if (!cs) return;
    free(cs->pixels);
    free(cs->scratch);
    memset(cs, 0, sizeof(*cs));
}

void tr_pw_cursor_state_set_visible(tr_pw_cursor_state_t *cs, bool show) {
    if (!cs) return;
    cs->show_cursor = show;
}

bool tr_pw_cursor_state_visible(const tr_pw_cursor_state_t *cs) {
    return cs != NULL && cs->show_cursor;
}

void tr_pw_cursor_state_set_cursor_visible(tr_pw_cursor_state_t *cs, bool visible) {
    if (!cs) return;
    cs->cursor_visible = visible;
}

bool tr_pw_cursor_state_is_cursor_visible(const tr_pw_cursor_state_t *cs) {
    return cs != NULL && cs->cursor_visible;
}

void tr_pw_cursor_state_clear_bitmap(tr_pw_cursor_state_t *cs) {
    if (!cs) return;
    cs->has_bitmap = false;
    cs->cursor_visible = false;
    cs->width = 0u;
    cs->height = 0u;
    cs->stride = 0u;
}

bool tr_pw_cursor_state_update_bitmap(tr_pw_cursor_state_t *cs,
                                      uint32_t drm_format,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t stride,
                                      int32_t hot_x,
                                      int32_t hot_y,
                                      const uint8_t *pixels,
                                      size_t pixels_size) {
    if (!cs || !pixels || width == 0u || height == 0u || width > 512u || height > 512u) {
        return false;
    }
    if (drm_format != TR_DRM_FORMAT_ARGB8888 && drm_format != TR_DRM_FORMAT_XRGB8888 &&
        drm_format != TR_DRM_FORMAT_ABGR8888 && drm_format != TR_DRM_FORMAT_XBGR8888) {
        return false;
    }
    uint32_t min_stride = width * 4u;
    uint32_t use_stride = (stride >= min_stride) ? stride : min_stride;
    size_t need = (size_t)use_stride * (size_t)height;
    if (pixels_size < need) {
        return false;
    }
    if (cs->pixels_cap < need) {
        uint8_t *nb = (uint8_t *)realloc(cs->pixels, need);
        if (!nb) {
            return false;
        }
        cs->pixels = nb;
        cs->pixels_cap = need;
    }
    memcpy(cs->pixels, pixels, need);
    cs->drm_format = drm_format;
    cs->width = width;
    cs->height = height;
    cs->stride = use_stride;
    cs->hot_x = hot_x;
    cs->hot_y = hot_y;
    cs->has_bitmap = true;
    cs->cursor_visible = true;
    return true;
}

void tr_pw_cursor_state_handle_meta(tr_pw_cursor_state_t *cs,
                                    uint32_t cursor_id,
                                    int32_t pos_x,
                                    int32_t pos_y,
                                    bool has_bitmap_hdr,
                                    uint32_t spa_bitmap_fmt,
                                    uint32_t bmp_w,
                                    uint32_t bmp_h,
                                    uint32_t bmp_stride,
                                    uint32_t bmp_offset,
                                    int32_t hot_x,
                                    int32_t hot_y,
                                    const uint8_t *pixels,
                                    size_t pixels_size,
                                    int32_t *out_x,
                                    int32_t *out_y,
                                    bool *out_has_pos) {
    if (!cs) return;
    if (cursor_id == 0u) {
        tr_pw_cursor_state_set_cursor_visible(cs, false);
        return;
    }
    if (out_x) *out_x = pos_x;
    if (out_y) *out_y = pos_y;
    if (out_has_pos) *out_has_pos = true;

    if (!has_bitmap_hdr) {
        tr_pw_cursor_state_set_cursor_visible(cs, cs->has_bitmap);
        return;
    }
    if (spa_bitmap_fmt == 0u || bmp_offset == 0u || bmp_w == 0u || bmp_h == 0u) {
        tr_pw_cursor_state_clear_bitmap(cs);
        return;
    }
    uint32_t drm_fmt = tr_pw_spa_format_to_drm(spa_bitmap_fmt);
    if (drm_fmt != 0u && pixels != NULL) {
        (void)tr_pw_cursor_state_update_bitmap(
            cs, drm_fmt, bmp_w, bmp_h, bmp_stride, hot_x, hot_y, pixels, pixels_size);
    }
}

const uint8_t *tr_pw_cursor_state_apply(tr_pw_cursor_state_t *cs,
                                        const uint8_t *src_frame,
                                        size_t src_size,
                                        uint32_t frame_w,
                                        uint32_t frame_h,
                                        uint32_t frame_stride,
                                        uint32_t frame_drm_fmt,
                                        int32_t pos_x,
                                        int32_t pos_y) {
    if (!cs || !src_frame || src_size == 0u ||
        !cs->show_cursor || !cs->cursor_visible || !cs->has_bitmap) {
        return src_frame;
    }
    if (frame_w == 0u || frame_h == 0u || frame_stride < frame_w * 4u ||
        src_size < (size_t)frame_stride * (size_t)frame_h) {
        return src_frame;
    }

    int32_t dst_x0 = pos_x - cs->hot_x;
    int32_t dst_y0 = pos_y - cs->hot_y;
    int32_t dst_x1 = dst_x0 + (int32_t)cs->width;
    int32_t dst_y1 = dst_y0 + (int32_t)cs->height;
    if (dst_x1 <= 0 || dst_y1 <= 0 ||
        dst_x0 >= (int32_t)frame_w || dst_y0 >= (int32_t)frame_h) {
        return src_frame;
    }

    if (cs->scratch_cap < src_size) {
        uint8_t *nb = (uint8_t *)realloc(cs->scratch, src_size);
        if (!nb) {
            return src_frame;
        }
        cs->scratch = nb;
        cs->scratch_cap = src_size;
    }
    memcpy(cs->scratch, src_frame, src_size);

    const bool dst_is_rgbx = (frame_drm_fmt == TR_DRM_FORMAT_ABGR8888 ||
                              frame_drm_fmt == TR_DRM_FORMAT_XBGR8888);
    const bool src_is_rgbx = (cs->drm_format == TR_DRM_FORMAT_ABGR8888 ||
                              cs->drm_format == TR_DRM_FORMAT_XBGR8888);
    const bool src_has_alpha = (cs->drm_format == TR_DRM_FORMAT_ARGB8888 ||
                                cs->drm_format == TR_DRM_FORMAT_ABGR8888);
    const int dr = dst_is_rgbx ? 0 : 2;
    const int db = dst_is_rgbx ? 2 : 0;
    const int sr = src_is_rgbx ? 0 : 2;
    const int sb = src_is_rgbx ? 2 : 0;

    int32_t cy_start = (dst_y0 < 0) ? -dst_y0 : 0;
    int32_t cx_start = (dst_x0 < 0) ? -dst_x0 : 0;
    int32_t cy_end = (dst_y1 > (int32_t)frame_h) ? ((int32_t)frame_h - dst_y0) : (int32_t)cs->height;
    int32_t cx_end = (dst_x1 > (int32_t)frame_w) ? ((int32_t)frame_w - dst_x0) : (int32_t)cs->width;

    for (int32_t cy = cy_start; cy < cy_end; ++cy) {
        uint8_t *drow = cs->scratch + (size_t)(dst_y0 + cy) * frame_stride;
        const uint8_t *srow = cs->pixels + (size_t)cy * cs->stride;
        for (int32_t cx = cx_start; cx < cx_end; ++cx) {
            const uint8_t *sp = srow + (size_t)cx * 4u;
            uint8_t a = src_has_alpha ? sp[3] : 255u;
            if (a == 0u) {
                continue;
            }
            uint8_t *dp = drow + (size_t)(dst_x0 + cx) * 4u;
            if (a == 255u) {
                dp[dr] = sp[sr];
                dp[1]  = sp[1];
                dp[db] = sp[sb];
                dp[3]  = 255u;
            } else {
                uint32_t inv = 255u - (uint32_t)a;
                dp[dr] = (uint8_t)((sp[sr] * (uint32_t)a + dp[dr] * inv + 127u) / 255u);
                dp[1]  = (uint8_t)((sp[1]  * (uint32_t)a + dp[1]  * inv + 127u) / 255u);
                dp[db] = (uint8_t)((sp[sb] * (uint32_t)a + dp[db] * inv + 127u) / 255u);
                dp[3]  = 255u;
            }
        }
    }
    return cs->scratch;
}
