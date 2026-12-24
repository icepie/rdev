#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_vaapi_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static uint8_t compute_h264_level_idc(uint32_t w, uint32_t h, uint32_t fps) {
    uint64_t mbs = (uint64_t)((w + 15U) / 16U) * (uint64_t)((h + 15U) / 16U);
    uint64_t mbps = mbs * (uint64_t)(fps > 0 ? fps : 60U);
    if (mbs > 22080ULL || mbps > 983040ULL) {
        return 52; /* Level 5.2 */
    }
    if (mbs > 8704ULL || mbps > 522240ULL) {
        return 51; /* Level 5.1 */
    }
    if (mbps > 245760ULL) {
        return 42; /* Level 4.2 */
    }
    return 41; /* Level 4.1 */
}

static uint8_t compute_hevc_level_idc(uint32_t w, uint32_t h, uint32_t fps) {
    uint64_t luma = (uint64_t)w * (uint64_t)h;
    uint64_t rate = luma * (uint64_t)(fps > 0 ? fps : 60U);
    if (luma > 2228224ULL || rate > 267386880ULL) {
        return 153; /* Level 5.1 (5.1 * 30) */
    }
    if (rate > 133693440ULL) {
        return 150; /* Level 5.0 */
    }
    return 123; /* Level 4.1 */
}

static uint32_t vaapi_surface_align(const tr_vaapi_ctx_t *enc) {
    uint32_t align = 16U;
    if (enc->codec == TR_CODEC_HEVC && enc->hevc_geom.min_cb_size > align) {
        align = enc->hevc_geom.min_cb_size;
    }
    return align;
}

static void compute_encode_dims(uint32_t src_w, uint32_t src_h,
                                uint32_t max_w, uint32_t max_h,
                                bool is_hevc, uint32_t align,
                                uint32_t *out_w, uint32_t *out_h) {
    if (is_hevc) {
        if (max_w == 0U || max_w > 3840U) max_w = 3840U;
        if (max_h == 0U || max_h > 2160U) max_h = 2160U;
    }

    uint32_t mask = (align >= 16U ? align : 16U) - 1U;
    uint32_t ew = (src_w > 1U) ? (src_w & ~1U) : 2U;
    uint32_t eh = (src_h > 1U) ? (src_h & ~1U) : 2U;

    uint32_t lim_w = (max_w >= 64U) ? (max_w & ~mask) : 0U;
    uint32_t lim_h = (max_h >= 64U) ? (max_h & ~mask) : 0U;

    uint32_t aw = (ew + mask) & ~mask;
    uint32_t ah = (eh + mask) & ~mask;

    if ((lim_w > 0U && aw > lim_w) || (lim_h > 0U && ah > lim_h)) {
        double sx = (lim_w > 0U && aw > lim_w) ? ((double)lim_w / (double)src_w) : 1.0;
        double sy = (lim_h > 0U && ah > lim_h) ? ((double)lim_h / (double)src_h) : 1.0;
        double s = (sx < sy) ? sx : sy;
        ew = (uint32_t)((double)src_w * s) & ~1U;
        eh = (uint32_t)((double)src_h * s) & ~1U;
        if (ew < 16U) ew = 16U;
        if (eh < 16U) eh = 16U;
        if (lim_w > 0U && ((ew + mask) & ~mask) > lim_w) ew = lim_w;
        if (lim_h > 0U && ((eh + mask) & ~mask) > lim_h) eh = lim_h;
    }

    *out_w = ew;
    *out_h = eh;
}

static void vaapi_free_encode_resources(tr_vaapi_ctx_t *enc) {
    if (!enc->dpy) {
        return;
    }
    if (enc->has_upload_image) {
        enc->libs.vaDestroyImage(enc->dpy, enc->upload_image.image_id);
        enc->has_upload_image = false;
    }
    if (enc->vpp_ctx_id != VA_INVALID_ID) {
        enc->libs.vaDestroyContext(enc->dpy, enc->vpp_ctx_id);
        enc->vpp_ctx_id = VA_INVALID_ID;
    }
    if (enc->vpp_cfg_id != VA_INVALID_ID) {
        enc->libs.vaDestroyConfig(enc->dpy, enc->vpp_cfg_id);
        enc->vpp_cfg_id = VA_INVALID_ID;
    }
    enc->vpp_ready = false;

    if (enc->coded_buf != VA_INVALID_ID) {
        enc->libs.vaDestroyBuffer(enc->dpy, enc->coded_buf);
        enc->coded_buf = VA_INVALID_ID;
    }
    if (enc->enc_ctx_id != VA_INVALID_ID) {
        enc->libs.vaDestroyContext(enc->dpy, enc->enc_ctx_id);
        enc->enc_ctx_id = VA_INVALID_ID;
    }

    VASurfaceID surfs[3];
    int nsurfs = 0;
    if (enc->input_surface != VA_INVALID_SURFACE) {
        surfs[nsurfs++] = enc->input_surface;
        enc->input_surface = VA_INVALID_SURFACE;
    }
    for (int i = 0; i < 2; i++) {
        if (enc->recon_surfaces[i] != VA_INVALID_SURFACE) {
            surfs[nsurfs++] = enc->recon_surfaces[i];
            enc->recon_surfaces[i] = VA_INVALID_SURFACE;
        }
    }
    if (nsurfs > 0) {
        enc->libs.vaDestroySurfaces(enc->dpy, surfs, nsurfs);
    }
}

static bool vaapi_alloc_encode_resources(tr_vaapi_ctx_t *enc) {
    uint32_t mask = vaapi_surface_align(enc) - 1U;
    enc->aligned_w = (enc->enc_w + mask) & ~mask;
    enc->aligned_h = (enc->enc_h + mask) & ~mask;
    enc->level_idc = (enc->codec == TR_CODEC_HEVC)
        ? compute_hevc_level_idc(enc->enc_w, enc->enc_h, enc->fps)
        : compute_h264_level_idc(enc->enc_w, enc->enc_h, enc->fps);

    VASurfaceAttrib surf_attrib;
    memset(&surf_attrib, 0, sizeof(surf_attrib));
    surf_attrib.type          = VASurfaceAttribPixelFormat;
    surf_attrib.flags         = VA_SURFACE_ATTRIB_SETTABLE;
    surf_attrib.value.type    = VAGenericValueTypeInteger;
    surf_attrib.value.value.i = (int32_t)VA_FOURCC_NV12;

    VASurfaceID surfs[3] = { VA_INVALID_SURFACE, VA_INVALID_SURFACE, VA_INVALID_SURFACE };
    VAStatus st = enc->libs.vaCreateSurfaces(enc->dpy, VA_RT_FORMAT_YUV420,
                                             enc->aligned_w, enc->aligned_h,
                                             surfs, 3, &surf_attrib, 1);
    if (st != VA_STATUS_SUCCESS) {
        st = enc->libs.vaCreateSurfaces(enc->dpy, VA_RT_FORMAT_YUV420,
                                        enc->aligned_w, enc->aligned_h,
                                        surfs, 3, NULL, 0);
        if (st != VA_STATUS_SUCCESS) {
            fprintf(stderr, "[vaapi] vaCreateSurfaces(NV12) failed: %d\n", st);
            return false;
        }
    }
    enc->input_surface     = surfs[0];
    enc->recon_surfaces[0] = surfs[1];
    enc->recon_surfaces[1] = surfs[2];

    st = enc->libs.vaCreateContext(enc->dpy, enc->enc_cfg_id,
                                   (int)enc->aligned_w, (int)enc->aligned_h,
                                   VA_PROGRESSIVE, surfs, 3, &enc->enc_ctx_id);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaCreateContext failed: %d\n", st);
        vaapi_free_encode_resources(enc);
        return false;
    }

    unsigned int coded_size = enc->aligned_w * enc->aligned_h * 3U / 2U;
    if (coded_size < 1024U * 1024U) {
        coded_size = 1024U * 1024U;
    }
    st = enc->libs.vaCreateBuffer(enc->dpy, enc->enc_ctx_id, VAEncCodedBufferType,
                                  coded_size, 1, NULL, &enc->coded_buf);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaCreateBuffer(VAEncCodedBufferType) failed: %d\n", st);
        vaapi_free_encode_resources(enc);
        return false;
    }

    enc->frame_num     = 0;
    enc->poc           = 0;
    enc->idr_pic_id    = 0;
    enc->cur_recon_idx = 0;
    enc->ref_recon_idx = 0;
    enc->first_frame   = true;
    enc->has_ref       = false;
    return true;
}

static bool vaapi_try_downscale_locked(tr_vaapi_ctx_t *enc) {
    uint32_t target_w = 0U, target_h = 0U;
    if (enc->aligned_w > 3840U || enc->aligned_h > 2160U) {
        target_w = 3840U;
        target_h = 2160U;
    } else if (enc->aligned_w > 1920U || enc->aligned_h > 1080U) {
        target_w = 1920U;
        target_h = 1080U;
    } else {
        return false;
    }
    uint32_t fb_w = (enc->max_pic_w > 0U && enc->max_pic_w < target_w) ? enc->max_pic_w : target_w;
    uint32_t fb_h = (enc->max_pic_h > 0U && enc->max_pic_h < target_h) ? enc->max_pic_h : target_h;
    uint32_t new_w = 0, new_h = 0;
    compute_encode_dims(enc->width, enc->height, fb_w, fb_h,
                        enc->codec == TR_CODEC_HEVC, vaapi_surface_align(enc),
                        &new_w, &new_h);
    if (new_w == enc->enc_w && new_h == enc->enc_h) {
        return false;
    }

    tr_vaapi_dmabuf_cache_clear(enc);
    vaapi_free_encode_resources(enc);
    enc->enc_w = new_w;
    enc->enc_h = new_h;
    if (!vaapi_alloc_encode_resources(enc)) {
        return false;
    }
    fprintf(stderr, "[vaapi] %s %ux%u scaled to %ux%u\n",
            enc->backend_tag, enc->width, enc->height, enc->enc_w, enc->enc_h);
    return true;
}

void tr_vaapi_destroy(void *ctx_ptr) {
    tr_vaapi_ctx_t *enc = (tr_vaapi_ctx_t *)ctx_ptr;
    if (!enc) {
        return;
    }

    pthread_mutex_lock(&enc->lock);

    if (enc->dpy) {
        tr_vaapi_dmabuf_cache_clear(enc);
        vaapi_free_encode_resources(enc);
        if (enc->enc_cfg_id != VA_INVALID_ID) {
            enc->libs.vaDestroyConfig(enc->dpy, enc->enc_cfg_id);
            enc->enc_cfg_id = VA_INVALID_ID;
        }
        enc->libs.vaTerminate(enc->dpy);
        enc->dpy = NULL;
    }

    if (enc->drm_fd >= 0) {
        close(enc->drm_fd);
        enc->drm_fd = -1;
    }

    free(enc->pkt_buf);
    enc->pkt_buf = NULL;
    enc->pkt_cap = 0;

    tr_vaapi_unload_libs(&enc->libs);
    pthread_mutex_unlock(&enc->lock);
    pthread_mutex_destroy(&enc->lock);
    free(enc);
}

void *tr_vaapi_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata) {
    if (!cfg || !on_pkt || cfg->width == 0 || cfg->height == 0) {
        return NULL;
    }

    tr_vaapi_ctx_t *enc = (tr_vaapi_ctx_t *)calloc(1, sizeof(*enc));
    if (!enc) {
        return NULL;
    }
    pthread_mutex_init(&enc->lock, NULL);

    enc->drm_fd            = -1;
    enc->enc_cfg_id        = VA_INVALID_ID;
    enc->enc_ctx_id        = VA_INVALID_ID;
    enc->vpp_cfg_id        = VA_INVALID_ID;
    enc->vpp_ctx_id        = VA_INVALID_ID;
    enc->input_surface     = VA_INVALID_SURFACE;
    enc->recon_surfaces[0] = VA_INVALID_SURFACE;
    enc->recon_surfaces[1] = VA_INVALID_SURFACE;
    enc->coded_buf         = VA_INVALID_ID;
    for (int i = 0; i < TR_VAAPI_DMABUF_CACHE_SIZE; i++) {
        enc->dmabuf_cache[i].fd      = -1;
        enc->dmabuf_cache[i].surface = VA_INVALID_SURFACE;
    }

    enc->codec            = cfg->codec;
    enc->width            = cfg->width;
    enc->height           = cfg->height;
    enc->fps              = cfg->fps > 0 ? cfg->fps : 60U;
    enc->bitrate_bps      = cfg->bitrate_bps > 0 ? cfg->bitrate_bps : 8000000U;
    enc->h264_profile_idc = cfg->h264_profile_idc ? cfg->h264_profile_idc : 100U;
    enc->on_pkt           = on_pkt;
    enc->userdata         = userdata;
    enc->first_frame      = true;
    snprintf(enc->backend_tag, sizeof(enc->backend_tag), "%s",
             cfg->codec == TR_CODEC_HEVC ? "vaapi_hevc" : "vaapi_h264");

    if (!tr_vaapi_load_libs(&enc->libs)) {
        tr_vaapi_destroy(enc);
        return NULL;
    }

    if (!tr_vaapi_open_display(&enc->libs, enc->codec, enc->h264_profile_idc,
                               cfg->preferred_render_idx,
                               &enc->drm_fd, &enc->dpy,
                               &enc->va_profile, &enc->va_entrypoint,
                               &enc->rc_mode, &enc->packed_hdr_caps)) {
        tr_vaapi_destroy(enc);
        return NULL;
    }

    uint32_t max_pic_w = 0;
    uint32_t max_pic_h = 0;
    VAConfigAttrib dim_attribs[2];
    dim_attribs[0].type  = VAConfigAttribMaxPictureWidth;
    dim_attribs[0].value = 0;
    dim_attribs[1].type  = VAConfigAttribMaxPictureHeight;
    dim_attribs[1].value = 0;
    if (enc->libs.vaGetConfigAttributes(enc->dpy, enc->va_profile, enc->va_entrypoint,
                                        dim_attribs, 2) == VA_STATUS_SUCCESS) {
        if (dim_attribs[0].value != VA_ATTRIB_NOT_SUPPORTED && dim_attribs[0].value >= 256U) {
            max_pic_w = dim_attribs[0].value;
        }
        if (dim_attribs[1].value != VA_ATTRIB_NOT_SUPPORTED && dim_attribs[1].value >= 256U) {
            max_pic_h = dim_attribs[1].value;
        }
    }

    const char *vendor = enc->libs.vaQueryVendorString
        ? enc->libs.vaQueryVendorString(enc->dpy)
        : NULL;
    enc->is_intel_ihd = (vendor && strstr(vendor, "iHD") != NULL);

    if (enc->codec == TR_CODEC_HEVC) {
        VAConfigAttrib hevc_attribs[2];
        hevc_attribs[0].type  = VAConfigAttribEncHEVCBlockSizes;
        hevc_attribs[0].value = VA_ATTRIB_NOT_SUPPORTED;
        hevc_attribs[1].type  = VAConfigAttribEncHEVCFeatures;
        hevc_attribs[1].value = VA_ATTRIB_NOT_SUPPORTED;
        uint32_t bs_val   = VA_ATTRIB_NOT_SUPPORTED;
        uint32_t feat_val = VA_ATTRIB_NOT_SUPPORTED;
        if (enc->libs.vaGetConfigAttributes(enc->dpy, enc->va_profile, enc->va_entrypoint,
                                            hevc_attribs, 2) == VA_STATUS_SUCCESS) {
            bs_val   = hevc_attribs[0].value;
            feat_val = hevc_attribs[1].value;
        }
        tr_vaapi_hevc_select_geom(bs_val, enc->va_entrypoint, vendor, &enc->hevc_geom);
        enc->hevc_amp_enabled = tr_vaapi_hevc_select_amp(feat_val);
    }

    enc->max_pic_w = max_pic_w;
    enc->max_pic_h = max_pic_h;
    compute_encode_dims(cfg->width, cfg->height, max_pic_w, max_pic_h,
                        enc->codec == TR_CODEC_HEVC, vaapi_surface_align(enc),
                        &enc->enc_w, &enc->enc_h);

    /* Create encode VAConfig */
    VAConfigAttrib cfg_attribs[3];
    int nattribs = 0;
    cfg_attribs[nattribs].type  = VAConfigAttribRTFormat;
    cfg_attribs[nattribs].value = VA_RT_FORMAT_YUV420;
    nattribs++;

    cfg_attribs[nattribs].type  = VAConfigAttribRateControl;
    cfg_attribs[nattribs].value = enc->rc_mode;
    nattribs++;

    uint32_t want_packed = enc->packed_hdr_caps &
                           (VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_PICTURE |
                            VA_ENC_PACKED_HEADER_SLICE);
    if (want_packed != 0) {
        cfg_attribs[nattribs].type  = VAConfigAttribEncPackedHeaders;
        cfg_attribs[nattribs].value = want_packed;
        nattribs++;
    }
    enc->packed_hdr_caps = want_packed;

    VAStatus st = enc->libs.vaCreateConfig(enc->dpy, enc->va_profile, enc->va_entrypoint,
                                           cfg_attribs, nattribs, &enc->enc_cfg_id);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaCreateConfig failed: %d\n", st);
        tr_vaapi_destroy(enc);
        return NULL;
    }

    if (!vaapi_alloc_encode_resources(enc)) {
        tr_vaapi_destroy(enc);
        return NULL;
    }

    if (enc->enc_w != enc->width || enc->enc_h != enc->height) {
        fprintf(stderr, "[vaapi] %s %ux%u scaled to %ux%u\n",
                enc->backend_tag, enc->width, enc->height, enc->enc_w, enc->enc_h);
    }

    return enc;
}

int tr_vaapi_encode(void *ctx_ptr, const tr_frame_t *frame, bool force_idr) {
    tr_vaapi_ctx_t *enc = (tr_vaapi_ctx_t *)ctx_ptr;
    if (!enc || !frame) {
        return -1;
    }
    if (frame->width == 0 || frame->height == 0 ||
        frame->width > 16384u || frame->height > 16384u) {
        return -1;
    }
    if (frame->is_dmabuf) {
        if (frame->dmabuf_fd < 0) {
            return -1;
        }
    } else if (!frame->shm_data) {
        return -1;
    }

    pthread_mutex_lock(&enc->lock);

    double t0 = mono_ms();
    int rc = -1;
    VABufferID bufs[16];
    int nbufs = 0;
    bool mapped = false;
    bool retried_downscale = false;

retry_encode:
    nbufs = 0;
    mapped = false;

    /* Stage 1: ingest frame into enc->input_surface (NV12) */
    if (frame->is_dmabuf) {
        if (tr_vaapi_import_dmabuf_via_vpp(enc, frame) != 0) {
            goto done;
        }
    } else {
        if (tr_vaapi_upload_shm_to_nv12(enc, frame) != 0) {
            goto done;
        }
    }

    /* Stage 2: build sequence/picture/slice/RC/packed-header VA buffers */
    bool is_idr = force_idr || enc->first_frame || !enc->has_ref;
    if (is_idr) {
        enc->frame_num = 0;
        enc->poc       = 0;
        if (!enc->first_frame) {
            enc->idr_pic_id++;
        }
    }

    if (enc->codec == TR_CODEC_HEVC) {
        if (tr_vaapi_build_hevc_buffers(enc, is_idr, bufs, &nbufs, 16) != 0) {
            goto done;
        }
    } else {
        if (tr_vaapi_build_h264_buffers(enc, is_idr, bufs, &nbufs, 16) != 0) {
            goto done;
        }
    }

    /* Stage 3: submit encode job */
    VAStatus st = enc->libs.vaBeginPicture(enc->dpy, enc->enc_ctx_id, enc->input_surface);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaBeginPicture failed: %d\n", st);
        goto done;
    }
    st = enc->libs.vaRenderPicture(enc->dpy, enc->enc_ctx_id, bufs, nbufs);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaRenderPicture failed: %d\n", st);
        enc->libs.vaEndPicture(enc->dpy, enc->enc_ctx_id);
        goto done;
    }
    st = enc->libs.vaEndPicture(enc->dpy, enc->enc_ctx_id);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaEndPicture failed: %d\n", st);
        goto done;
    }

    st = enc->libs.vaSyncSurface(enc->dpy, enc->input_surface);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "[vaapi] vaSyncSurface failed: %d\n", st);
        goto done;
    }

    /* Stage 4: map coded bitstream and emit packet */
    VACodedBufferSegment *seg = NULL;
    st = enc->libs.vaMapBuffer(enc->dpy, enc->coded_buf, (void **)&seg);
    if (st != VA_STATUS_SUCCESS || !seg) {
        if (st == VA_STATUS_ERROR_ENCODING_ERROR && !retried_downscale) {
            for (int i = 0; i < nbufs; i++) {
                enc->libs.vaDestroyBuffer(enc->dpy, bufs[i]);
            }
            nbufs = 0;
            if (vaapi_try_downscale_locked(enc)) {
                retried_downscale = true;
                force_idr = true;
                goto retry_encode;
            }
        }
        fprintf(stderr, "[vaapi] vaMapBuffer(coded_buf) failed: %d\n", st);
        goto done;
    }
    mapped = true;

    double encode_ms = mono_ms() - t0;

    if (seg->next == NULL) {
        if (seg->buf && seg->size > 0) {
            tr_encoded_pkt_t pkt;
            pkt.data        = (const uint8_t *)seg->buf;
            pkt.size        = (size_t)seg->size;
            pkt.pts_us      = frame->pts_us;
            pkt.is_keyframe = is_idr;
            pkt.encode_ms   = encode_ms;
            enc->on_pkt(&pkt, enc->userdata);
        }
    } else {
        size_t total = 0;
        for (VACodedBufferSegment *s = seg; s; s = (VACodedBufferSegment *)s->next) {
            total += (size_t)s->size;
        }
        if (total > 0) {
            if (total > enc->pkt_cap) {
                uint8_t *nb = (uint8_t *)realloc(enc->pkt_buf, total);
                if (!nb) {
                    goto done;
                }
                enc->pkt_buf = nb;
                enc->pkt_cap = total;
            }
            size_t off = 0;
            for (VACodedBufferSegment *s = seg; s; s = (VACodedBufferSegment *)s->next) {
                if (s->buf && s->size > 0) {
                    memcpy(enc->pkt_buf + off, s->buf, (size_t)s->size);
                    off += (size_t)s->size;
                }
            }
            tr_encoded_pkt_t pkt;
            pkt.data        = enc->pkt_buf;
            pkt.size        = total;
            pkt.pts_us      = frame->pts_us;
            pkt.is_keyframe = is_idr;
            pkt.encode_ms   = encode_ms;
            enc->on_pkt(&pkt, enc->userdata);
        }
    }

    /* Update reference tracking for next P-frame */
    enc->first_frame    = false;
    enc->bitrate_dirty  = false;
    enc->has_ref        = true;
    enc->ref_recon_idx  = enc->cur_recon_idx;
    enc->cur_recon_idx ^= 1;
    enc->prev_frame_num = enc->frame_num;
    enc->prev_poc       = enc->poc;
    enc->frame_num      = (enc->frame_num + 1U) & 0xFFU;
    enc->poc           += (enc->codec == TR_CODEC_HEVC) ? 1 : 2;

    rc = 0;

done:
    if (mapped) {
        enc->libs.vaUnmapBuffer(enc->dpy, enc->coded_buf);
    }
    for (int i = 0; i < nbufs; i++) {
        enc->libs.vaDestroyBuffer(enc->dpy, bufs[i]);
    }
    pthread_mutex_unlock(&enc->lock);
    return rc;
}

int tr_vaapi_set_bitrate(void *ctx_ptr, uint32_t bitrate_bps) {
    tr_vaapi_ctx_t *enc = (tr_vaapi_ctx_t *)ctx_ptr;
    if (!enc || bitrate_bps == 0) {
        return -1;
    }

    pthread_mutex_lock(&enc->lock);
    if (bitrate_bps != enc->bitrate_bps) {
        enc->bitrate_bps   = bitrate_bps;
        enc->bitrate_dirty = true;
    }
    pthread_mutex_unlock(&enc->lock);
    return 0;
}

const char *tr_vaapi_backend_name(const void *ctx_ptr) {
    const tr_vaapi_ctx_t *enc = (const tr_vaapi_ctx_t *)ctx_ptr;
    return enc ? enc->backend_tag : "vaapi";
}
