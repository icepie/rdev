#include "tr_vaapi_internal.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static inline uint8_t clamp_u8(int v, int lo, int hi) {
    if (v < lo) return (uint8_t)lo;
    if (v > hi) return (uint8_t)hi;
    return (uint8_t)v;
}

static void rgb32_to_nv12_bt709(const uint8_t *src, uint32_t src_stride,
                                uint32_t width, uint32_t height,
                                uint32_t drm_format,
                                uint8_t *dst_y, uint32_t y_pitch,
                                uint8_t *dst_uv, uint32_t uv_pitch) {
    const bool is_rgbx = (drm_format == TR_DRM_FORMAT_ABGR8888 ||
                          drm_format == TR_DRM_FORMAT_XBGR8888);
    const int r_off = is_rgbx ? 0 : 2;
    const int g_off = 1;
    const int b_off = is_rgbx ? 2 : 0;

    for (uint32_t y = 0; y < height; y += 2U) {
        const uint8_t *row0 = src + (size_t)y * src_stride;
        const uint8_t *row1 = (y + 1U < height) ? (row0 + src_stride) : row0;
        uint8_t *y0 = dst_y + (size_t)y * y_pitch;
        uint8_t *y1 = (y + 1U < height) ? (y0 + y_pitch) : NULL;
        uint8_t *uv = dst_uv + (size_t)(y >> 1) * uv_pitch;

        for (uint32_t x = 0; x < width; x += 2U) {
            const uint8_t *p00 = row0 + (size_t)x * 4U;
            const uint8_t *p01 = (x + 1U < width) ? (p00 + 4U) : p00;
            const uint8_t *p10 = row1 + (size_t)x * 4U;
            const uint8_t *p11 = (x + 1U < width) ? (p10 + 4U) : p10;

            int r00 = p00[r_off], g00 = p00[g_off], b00 = p00[b_off];
            int r01 = p01[r_off], g01 = p01[g_off], b01 = p01[b_off];
            int r10 = p10[r_off], g10 = p10[g_off], b10 = p10[b_off];
            int r11 = p11[r_off], g11 = p11[g_off], b11 = p11[b_off];

            y0[x] = clamp_u8(((47 * r00 + 157 * g00 + 16 * b00 + 128) >> 8) + 16, 16, 235);
            if (x + 1U < width) {
                y0[x + 1U] = clamp_u8(((47 * r01 + 157 * g01 + 16 * b01 + 128) >> 8) + 16, 16, 235);
            }
            if (y1) {
                y1[x] = clamp_u8(((47 * r10 + 157 * g10 + 16 * b10 + 128) >> 8) + 16, 16, 235);
                if (x + 1U < width) {
                    y1[x + 1U] = clamp_u8(((47 * r11 + 157 * g11 + 16 * b11 + 128) >> 8) + 16, 16, 235);
                }
            }

            int r_avg = (r00 + r01 + r10 + r11 + 2) >> 2;
            int g_avg = (g00 + g01 + g10 + g11 + 2) >> 2;
            int b_avg = (b00 + b01 + b10 + b11 + 2) >> 2;

            uv[x]      = clamp_u8(((-26 * r_avg - 86 * g_avg + 112 * b_avg + 128) >> 8) + 128, 16, 240);
            uv[x + 1U] = clamp_u8(((112 * r_avg - 102 * g_avg - 10 * b_avg + 128) >> 8) + 128, 16, 240);
        }
    }
}

static void rgb32_to_nv12_bt709_scaled(const uint8_t *src, uint32_t src_stride,
                                       uint32_t src_w, uint32_t src_h,
                                       uint32_t dst_w, uint32_t dst_h,
                                       uint32_t drm_format,
                                       uint8_t *dst_y, uint32_t y_pitch,
                                       uint8_t *dst_uv, uint32_t uv_pitch) {
    const bool is_rgbx = (drm_format == TR_DRM_FORMAT_ABGR8888 ||
                          drm_format == TR_DRM_FORMAT_XBGR8888);
    const int r_off = is_rgbx ? 0 : 2;
    const int g_off = 1;
    const int b_off = is_rgbx ? 2 : 0;

    for (uint32_t dy = 0; dy < dst_h; dy += 2U) {
        uint32_t sy0 = (uint32_t)(((uint64_t)dy * src_h) / dst_h);
        uint32_t sy1 = (uint32_t)(((uint64_t)(dy + 1U) * src_h) / dst_h);
        if (sy0 >= src_h) sy0 = src_h - 1U;
        if (sy1 >= src_h) sy1 = src_h - 1U;

        const uint8_t *row0 = src + (size_t)sy0 * src_stride;
        const uint8_t *row1 = src + (size_t)sy1 * src_stride;
        uint8_t *y0 = dst_y + (size_t)dy * y_pitch;
        uint8_t *y1 = (dy + 1U < dst_h) ? (y0 + y_pitch) : NULL;
        uint8_t *uv = dst_uv + (size_t)(dy >> 1) * uv_pitch;

        for (uint32_t dx = 0; dx < dst_w; dx += 2U) {
            uint32_t sx0 = (uint32_t)(((uint64_t)dx * src_w) / dst_w);
            uint32_t sx1 = (uint32_t)(((uint64_t)(dx + 1U) * src_w) / dst_w);
            if (sx0 >= src_w) sx0 = src_w - 1U;
            if (sx1 >= src_w) sx1 = src_w - 1U;

            const uint8_t *p00 = row0 + (size_t)sx0 * 4U;
            const uint8_t *p01 = row0 + (size_t)sx1 * 4U;
            const uint8_t *p10 = row1 + (size_t)sx0 * 4U;
            const uint8_t *p11 = row1 + (size_t)sx1 * 4U;

            int r00 = p00[r_off], g00 = p00[g_off], b00 = p00[b_off];
            int r01 = p01[r_off], g01 = p01[g_off], b01 = p01[b_off];
            int r10 = p10[r_off], g10 = p10[g_off], b10 = p10[b_off];
            int r11 = p11[r_off], g11 = p11[g_off], b11 = p11[b_off];

            y0[dx] = clamp_u8(((47 * r00 + 157 * g00 + 16 * b00 + 128) >> 8) + 16, 16, 235);
            if (dx + 1U < dst_w) {
                y0[dx + 1U] = clamp_u8(((47 * r01 + 157 * g01 + 16 * b01 + 128) >> 8) + 16, 16, 235);
            }
            if (y1) {
                y1[dx] = clamp_u8(((47 * r10 + 157 * g10 + 16 * b10 + 128) >> 8) + 16, 16, 235);
                if (dx + 1U < dst_w) {
                    y1[dx + 1U] = clamp_u8(((47 * r11 + 157 * g11 + 16 * b11 + 128) >> 8) + 16, 16, 235);
                }
            }

            int r_avg = (r00 + r01 + r10 + r11 + 2) >> 2;
            int g_avg = (g00 + g01 + g10 + g11 + 2) >> 2;
            int b_avg = (b00 + b01 + b10 + b11 + 2) >> 2;

            uv[dx]      = clamp_u8(((-26 * r_avg - 86 * g_avg + 112 * b_avg + 128) >> 8) + 128, 16, 240);
            uv[dx + 1U] = clamp_u8(((112 * r_avg - 102 * g_avg - 10 * b_avg + 128) >> 8) + 128, 16, 240);
        }
    }
}

static void convert_frame_to_nv12(const tr_vaapi_ctx_t *enc, const tr_frame_t *frame,
                                  uint32_t src_stride,
                                  uint8_t *dst_y, uint32_t y_pitch,
                                  uint8_t *dst_uv, uint32_t uv_pitch) {
    if (frame->width == enc->enc_w && frame->height == enc->enc_h) {
        rgb32_to_nv12_bt709(frame->shm_data, src_stride,
                            frame->width, frame->height, frame->drm_format,
                            dst_y, y_pitch, dst_uv, uv_pitch);
    } else {
        rgb32_to_nv12_bt709_scaled(frame->shm_data, src_stride,
                                   frame->width, frame->height,
                                   enc->enc_w, enc->enc_h, frame->drm_format,
                                   dst_y, y_pitch, dst_uv, uv_pitch);
    }
}

static int ensure_upload_image(tr_vaapi_ctx_t *enc) {
    if (enc->has_upload_image) {
        return 0;
    }

    int max_fmt = enc->libs.vaMaxNumImageFormats(enc->dpy);
    if (max_fmt <= 0 || max_fmt > 64) {
        return -1;
    }
    VAImageFormat fmts[64];
    int count = 0;
    if (enc->libs.vaQueryImageFormats(enc->dpy, fmts, &count) != VA_STATUS_SUCCESS) {
        return -1;
    }

    VAImageFormat *nv12 = NULL;
    for (int i = 0; i < count; i++) {
        if (fmts[i].fourcc == VA_FOURCC_NV12) {
            nv12 = &fmts[i];
            break;
        }
    }
    if (!nv12) {
        fprintf(stderr, "[vaapi] NV12 image format not advertised by driver\n");
        return -1;
    }

    if (enc->libs.vaCreateImage(enc->dpy, nv12, (int)enc->aligned_w, (int)enc->aligned_h,
                                &enc->upload_image) != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaCreateImage(NV12) failed\n");
        return -1;
    }
    enc->has_upload_image = true;
    return 0;
}

int tr_vaapi_upload_shm_to_nv12(tr_vaapi_ctx_t *enc, const tr_frame_t *frame) {
    uint32_t src_stride = frame->stride ? frame->stride : frame->width * 4U;

    /* Fast path: try vaDeriveImage once if linear NV12 is directly mappable */
    if (!enc->derive_image_disabled && enc->libs.vaDeriveImage) {
        VAImage img;
        memset(&img, 0, sizeof(img));
        if (enc->libs.vaDeriveImage(enc->dpy, enc->input_surface, &img) == VA_STATUS_SUCCESS) {
            if (img.format.fourcc == VA_FOURCC_NV12 && img.num_planes >= 2) {
                void *mapped = NULL;
                if (enc->libs.vaMapBuffer(enc->dpy, img.buf, &mapped) == VA_STATUS_SUCCESS && mapped) {
                    uint8_t *base = (uint8_t *)mapped;
                    convert_frame_to_nv12(enc, frame, src_stride,
                                          base + img.offsets[0], img.pitches[0],
                                          base + img.offsets[1], img.pitches[1]);
                    enc->libs.vaUnmapBuffer(enc->dpy, img.buf);
                    enc->libs.vaDestroyImage(enc->dpy, img.image_id);
                    return 0;
                }
            }
            enc->libs.vaDestroyImage(enc->dpy, img.image_id);
        }
        enc->derive_image_disabled = true;
    }

    /* Universal fallback: vaCreateImage + vaPutImage */
    if (ensure_upload_image(enc) != 0) {
        return -1;
    }

    void *mapped = NULL;
    if (enc->libs.vaMapBuffer(enc->dpy, enc->upload_image.buf, &mapped) != VA_STATUS_SUCCESS || !mapped) {
        fprintf(stderr, "[vaapi] vaMapBuffer(upload_image) failed\n");
        return -1;
    }

    uint8_t *base = (uint8_t *)mapped;
    convert_frame_to_nv12(enc, frame, src_stride,
                          base + enc->upload_image.offsets[0], enc->upload_image.pitches[0],
                          base + enc->upload_image.offsets[1], enc->upload_image.pitches[1]);
    enc->libs.vaUnmapBuffer(enc->dpy, enc->upload_image.buf);

    VAStatus st = enc->libs.vaPutImage(enc->dpy, enc->input_surface, enc->upload_image.image_id,
                                       0, 0, enc->enc_w, enc->enc_h,
                                       0, 0, enc->enc_w, enc->enc_h);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaPutImage failed: %d\n", st);
        return -1;
    }
    return 0;
}

static uint32_t drm_format_to_va_fourcc(uint32_t drm_format) {
    switch (drm_format) {
        case TR_DRM_FORMAT_ARGB8888: return VA_FOURCC_BGRA;
        case TR_DRM_FORMAT_XRGB8888: return VA_FOURCC_BGRX;
        case TR_DRM_FORMAT_ABGR8888: return VA_FOURCC_RGBA;
        case TR_DRM_FORMAT_XBGR8888: return VA_FOURCC_RGBX;
        case TR_DRM_FORMAT_NV12:     return VA_FOURCC_NV12;
        default:                     return VA_FOURCC_BGRX;
    }
}

static bool init_vpp(tr_vaapi_ctx_t *enc) {
    if (enc->vpp_ready) {
        return true;
    }

    if (enc->libs.vaCreateConfig(enc->dpy, VAProfileNone, VAEntrypointVideoProc,
                                 NULL, 0, &enc->vpp_cfg_id) != VA_STATUS_SUCCESS) {
        return false;
    }

    if (enc->libs.vaCreateContext(enc->dpy, enc->vpp_cfg_id,
                                  (int)enc->aligned_w, (int)enc->aligned_h,
                                  VA_PROGRESSIVE, &enc->input_surface, 1,
                                  &enc->vpp_ctx_id) != VA_STATUS_SUCCESS) {
        enc->libs.vaDestroyConfig(enc->dpy, enc->vpp_cfg_id);
        enc->vpp_cfg_id = VA_INVALID_ID;
        return false;
    }

    enc->vpp_ready = true;
    return true;
}

void tr_vaapi_dmabuf_cache_clear(tr_vaapi_ctx_t *enc) {
    for (int i = 0; i < TR_VAAPI_DMABUF_CACHE_SIZE; i++) {
        if (enc->dmabuf_cache[i].surface != VA_INVALID_SURFACE) {
            enc->libs.vaDestroySurfaces(enc->dpy, &enc->dmabuf_cache[i].surface, 1);
            enc->dmabuf_cache[i].surface = VA_INVALID_SURFACE;
        }
        enc->dmabuf_cache[i].fd = -1;
        enc->dmabuf_cache[i].id = 0;
        enc->dmabuf_cache[i].last_used = 0;
    }
}

static int dmabuf_cache_acquire(tr_vaapi_ctx_t *enc, const tr_frame_t *frame,
                                uint32_t stride, uint32_t va_fourcc,
                                unsigned int rt_fmt, VASurfaceID *out_surf) {
    uint32_t num_planes = frame->dmabuf_num_planes;
    int plane_fds[TR_FRAME_MAX_PLANES];
    uint32_t plane_offsets[TR_FRAME_MAX_PLANES];
    uint32_t plane_strides[TR_FRAME_MAX_PLANES];
    memset(plane_offsets, 0, sizeof(plane_offsets));
    memset(plane_strides, 0, sizeof(plane_strides));
    for (int p = 0; p < TR_FRAME_MAX_PLANES; p++) {
        plane_fds[p] = -1;
    }

    if (num_planes > 0u && num_planes <= TR_FRAME_MAX_PLANES) {
        for (uint32_t p = 0; p < num_planes; p++) {
            plane_fds[p] = frame->dmabuf_plane_fds[p];
            plane_offsets[p] = frame->dmabuf_plane_offsets[p];
            plane_strides[p] = frame->dmabuf_plane_strides[p];
        }
        if (plane_strides[0] == 0u) {
            plane_strides[0] = stride;
        }
    } else {
        num_planes = 1u;
        plane_fds[0] = frame->dmabuf_fd;
        plane_offsets[0] = 0u;
        plane_strides[0] = stride;
    }

    if (enc->is_intel_ihd && frame->drm_modifier == 0ULL) {
        for (uint32_t p = 0; p < num_planes; p++) {
            if ((plane_strides[p] & 63U) != 0U) {
                fprintf(stderr, "[vaapi] unaligned linear DMA-BUF pitch=%u on Intel iHD\n",
                        plane_strides[p]);
                return -1;
            }
        }
    }

    for (int i = 0; i < TR_VAAPI_DMABUF_CACHE_SIZE; i++) {
        va_dmabuf_cache_entry_t *e = &enc->dmabuf_cache[i];
        if (e->surface != VA_INVALID_SURFACE &&
            e->fd == frame->dmabuf_fd &&
            e->id == frame->dmabuf_id &&
            frame->dmabuf_id != 0 &&
            e->width == frame->width &&
            e->height == frame->height &&
            e->stride == stride &&
            e->drm_format == frame->drm_format &&
            e->drm_modifier == frame->drm_modifier &&
            e->num_planes == num_planes &&
            memcmp(e->plane_fds, plane_fds, num_planes * sizeof(int)) == 0 &&
            memcmp(e->plane_offsets, plane_offsets, num_planes * sizeof(uint32_t)) == 0 &&
            memcmp(e->plane_strides, plane_strides, num_planes * sizeof(uint32_t)) == 0) {
            e->last_used = ++enc->dmabuf_cache_seq;
            *out_surf = e->surface;
            return i;
        }
    }

    VADRMPRIMESurfaceDescriptor desc;
    memset(&desc, 0, sizeof(desc));
    desc.fourcc               = va_fourcc;
    desc.width                = frame->width;
    desc.height               = frame->height;
    desc.num_layers           = 1;
    desc.layers[0].drm_format = frame->drm_format;
    desc.layers[0].num_planes = num_planes;

    for (uint32_t p = 0; p < num_planes; p++) {
        int pfd = plane_fds[p];
        if (pfd < 0) {
            return -1;
        }
        uint32_t obj_idx = desc.num_objects;
        for (uint32_t o = 0; o < desc.num_objects; o++) {
            if (desc.objects[o].fd == pfd) {
                obj_idx = o;
                break;
            }
        }
        if (obj_idx == desc.num_objects) {
            if (desc.num_objects >= 4u) {
                return -1;
            }
            off_t fd_size = lseek(pfd, 0, SEEK_END);
            uint32_t fallback_sz = (p == 0u) ? (plane_strides[0] * frame->height) : 0u;
            desc.objects[obj_idx].fd                  = pfd;
            desc.objects[obj_idx].size                = (fd_size > 0) ? (uint32_t)fd_size : fallback_sz;
            desc.objects[obj_idx].drm_format_modifier = frame->drm_modifier;
            desc.num_objects++;
        }
        desc.layers[0].object_index[p] = obj_idx;
        desc.layers[0].offset[p]       = plane_offsets[p];
        desc.layers[0].pitch[p]        = plane_strides[p];
    }

    VASurfaceAttrib attribs[2];
    memset(attribs, 0, sizeof(attribs));
    attribs[0].type          = VASurfaceAttribMemoryType;
    attribs[0].flags         = VA_SURFACE_ATTRIB_SETTABLE;
    attribs[0].value.type    = VAGenericValueTypeInteger;
    attribs[0].value.value.i = (int32_t)VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;

    attribs[1].type          = VASurfaceAttribExternalBufferDescriptor;
    attribs[1].flags         = VA_SURFACE_ATTRIB_SETTABLE;
    attribs[1].value.type    = VAGenericValueTypePointer;
    attribs[1].value.value.p = &desc;

    VASurfaceID src_surf = VA_INVALID_SURFACE;
    VAStatus st = enc->libs.vaCreateSurfaces(enc->dpy, rt_fmt, frame->width, frame->height,
                                             &src_surf, 1, attribs, 2);
    if (st != VA_STATUS_SUCCESS || src_surf == VA_INVALID_SURFACE) {
        fprintf(stderr, "[vaapi] vaCreateSurfaces(DRM_PRIME_2) failed: %d\n", st);
        return -1;
    }

    int slot = 0;
    for (int i = 0; i < TR_VAAPI_DMABUF_CACHE_SIZE; i++) {
        if (enc->dmabuf_cache[i].surface == VA_INVALID_SURFACE) {
            slot = i;
            break;
        }
        if (enc->dmabuf_cache[i].last_used < enc->dmabuf_cache[slot].last_used) {
            slot = i;
        }
    }

    va_dmabuf_cache_entry_t *dst = &enc->dmabuf_cache[slot];
    if (dst->surface != VA_INVALID_SURFACE) {
        enc->libs.vaDestroySurfaces(enc->dpy, &dst->surface, 1);
    }
    dst->fd           = frame->dmabuf_fd;
    dst->id           = frame->dmabuf_id;
    dst->width        = frame->width;
    dst->height       = frame->height;
    dst->stride       = stride;
    dst->drm_format   = frame->drm_format;
    dst->drm_modifier = frame->drm_modifier;
    dst->num_planes   = num_planes;
    memcpy(dst->plane_fds, plane_fds, sizeof(plane_fds));
    memcpy(dst->plane_offsets, plane_offsets, sizeof(plane_offsets));
    memcpy(dst->plane_strides, plane_strides, sizeof(plane_strides));
    dst->surface      = src_surf;
    dst->last_used    = ++enc->dmabuf_cache_seq;
    *out_surf = src_surf;
    return slot;
}

int tr_vaapi_import_dmabuf_via_vpp(tr_vaapi_ctx_t *enc, const tr_frame_t *frame) {
    if (!init_vpp(enc)) {
        fprintf(stderr, "[vaapi] VA-VPP not available for DMA-BUF conversion\n");
        return -1;
    }

    uint32_t stride = frame->stride ? frame->stride : frame->width * 4U;
    uint32_t va_fourcc = drm_format_to_va_fourcc(frame->drm_format);
    unsigned int rt_fmt = (va_fourcc == VA_FOURCC_NV12) ? VA_RT_FORMAT_YUV420 : VA_RT_FORMAT_RGB32;

    VASurfaceID src_surf = VA_INVALID_SURFACE;
    int cache_slot = dmabuf_cache_acquire(enc, frame, stride, va_fourcc, rt_fmt, &src_surf);
    if (cache_slot < 0 || src_surf == VA_INVALID_SURFACE) {
        return -1;
    }

    VARectangle src_region;
    src_region.x      = 0;
    src_region.y      = 0;
    src_region.width  = (uint16_t)frame->width;
    src_region.height = (uint16_t)frame->height;

    VARectangle dst_region;
    dst_region.x      = 0;
    dst_region.y      = 0;
    dst_region.width  = (uint16_t)enc->enc_w;
    dst_region.height = (uint16_t)enc->enc_h;

    VAProcPipelineParameterBuffer pp;
    memset(&pp, 0, sizeof(pp));
    pp.surface                = src_surf;
    pp.surface_region         = &src_region;
    pp.surface_color_standard = VAProcColorStandardBT709;
    pp.output_region          = &dst_region;
    pp.output_color_standard  = VAProcColorStandardBT709;
    pp.filter_flags           = VA_FILTER_SCALING_DEFAULT;
    pp.mirror_state           = frame->y_invert ? VA_MIRROR_VERTICAL : VA_MIRROR_NONE;
    pp.processing_mode        = VAProcPerformanceMode;

    pp.input_color_properties.color_range              = (va_fourcc == VA_FOURCC_NV12)
        ? VA_SOURCE_RANGE_REDUCED
        : VA_SOURCE_RANGE_FULL;
    pp.input_color_properties.colour_primaries         = 1; /* BT.709 */
    pp.input_color_properties.transfer_characteristics = 13; /* sRGB */
    pp.input_color_properties.matrix_coefficients      = (va_fourcc == VA_FOURCC_NV12) ? 1 : 0;

    pp.output_color_properties.color_range              = VA_SOURCE_RANGE_REDUCED;
    pp.output_color_properties.colour_primaries         = 1; /* BT.709 */
    pp.output_color_properties.transfer_characteristics = 13; /* sRGB */
    pp.output_color_properties.matrix_coefficients      = 1; /* BT.709 */

    VABufferID pp_buf = VA_INVALID_ID;
    int rc = -1;

    VAStatus st = enc->libs.vaCreateBuffer(enc->dpy, enc->vpp_ctx_id, VAProcPipelineParameterBufferType,
                                           (unsigned int)sizeof(pp), 1, &pp, &pp_buf);
    if (st != VA_STATUS_SUCCESS) {
        goto cleanup;
    }

    if (enc->libs.vaBeginPicture(enc->dpy, enc->vpp_ctx_id, enc->input_surface) != VA_STATUS_SUCCESS) {
        goto cleanup;
    }
    if (enc->libs.vaRenderPicture(enc->dpy, enc->vpp_ctx_id, &pp_buf, 1) != VA_STATUS_SUCCESS) {
        enc->libs.vaEndPicture(enc->dpy, enc->vpp_ctx_id);
        goto cleanup;
    }
    if (enc->libs.vaEndPicture(enc->dpy, enc->vpp_ctx_id) != VA_STATUS_SUCCESS) {
        goto cleanup;
    }

    rc = 0;

cleanup:
    if (pp_buf != VA_INVALID_ID) {
        enc->libs.vaDestroyBuffer(enc->dpy, pp_buf);
    }
    if (rc != 0 && cache_slot >= 0 && cache_slot < TR_VAAPI_DMABUF_CACHE_SIZE) {
        va_dmabuf_cache_entry_t *e = &enc->dmabuf_cache[cache_slot];
        if (e->surface != VA_INVALID_SURFACE) {
            enc->libs.vaDestroySurfaces(enc->dpy, &e->surface, 1);
            e->surface = VA_INVALID_SURFACE;
        }
        e->fd = -1;
        e->id = 0;
    }
    return rc;
}
