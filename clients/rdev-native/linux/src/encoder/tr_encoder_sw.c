#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_encoder.h"
#include "tr_sw_abi.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TR_SW_BACKEND_X264_BIT     1U
#define TR_SW_BACKEND_OPENH264_BIT 2U

#ifdef TR_SW_TEST_HOOKS
static unsigned int g_sw_backend_mask = TR_SW_BACKEND_X264_BIT | TR_SW_BACKEND_OPENH264_BIT;

void tr_sw_test_set_backend_mask(unsigned int mask) {
    g_sw_backend_mask = mask;
}
#else
#define g_sw_backend_mask (TR_SW_BACKEND_X264_BIT | TR_SW_BACKEND_OPENH264_BIT)
#endif

typedef enum {
    TR_SW_KIND_NONE = 0,
    TR_SW_KIND_X264 = 1,
    TR_SW_KIND_OPENH264 = 2,
} tr_sw_kind_t;

typedef struct {
    void *so;
    pfn_x264_param_default_preset param_default_preset;
    pfn_x264_param_parse param_parse;
    pfn_x264_param_apply_profile param_apply_profile;
    pfn_x264_picture_init picture_init;
    pfn_x264_encoder_open encoder_open;
    pfn_x264_encoder_reconfig encoder_reconfig;
    pfn_x264_encoder_encode encoder_encode;
    pfn_x264_encoder_close encoder_close;
} tr_x264_lib_t;

typedef struct {
    void *so;
    pfn_wels_create_encoder create_encoder;
    pfn_wels_destroy_encoder destroy_encoder;
    bool has_psnr_field;
} tr_wels_lib_t;

typedef struct {
    tr_sw_kind_t kind;
    tr_packet_cb on_pkt;
    void *userdata;

    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t bitrate_bps;
    int64_t frame_idx;

    uint8_t *i420_buf;
    size_t i420_cap;
    uint8_t *y_plane;
    uint8_t *u_plane;
    uint8_t *v_plane;
    uint32_t y_stride;
    uint32_t uv_stride;

    uint8_t *bs_buf;
    size_t bs_cap;

    tr_x264_lib_t x264_lib;
    tr_x264_t *x264;
    tr_x264_param_buf_t x264_param;

    tr_wels_lib_t wels_lib;
    tr_wels_encoder_t *wels;
} tr_sw_ctx_t;

static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static uint32_t sw_thread_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n <= 1) return 1U;
    if (n > 4) return 4U;
    return (uint32_t)n;
}

static uint32_t clamp_bitrate_bps(uint32_t bps) {
    if (bps < 200000U) return 200000U;
    if (bps > 50000000U) return 50000000U;
    return bps;
}

static int ensure_i420_planes(tr_sw_ctx_t *enc, uint32_t width, uint32_t height) {
    uint32_t y_stride = (width + 15U) & ~15U;
    uint32_t uv_w = width >> 1;
    uint32_t uv_h = height >> 1;
    uint32_t uv_stride = (uv_w + 15U) & ~15U;
    size_t y_bytes = (size_t)y_stride * (size_t)height;
    size_t uv_bytes = (size_t)uv_stride * (size_t)uv_h;
    size_t total = y_bytes + uv_bytes * 2U;

    if (total > enc->i420_cap) {
        uint8_t *buf = (uint8_t *)realloc(enc->i420_buf, total);
        if (!buf) {
            return -1;
        }
        enc->i420_buf = buf;
        enc->i420_cap = total;
    }

    enc->y_stride = y_stride;
    enc->uv_stride = uv_stride;
    enc->y_plane = enc->i420_buf;
    enc->u_plane = enc->y_plane + y_bytes;
    enc->v_plane = enc->u_plane + uv_bytes;
    return 0;
}

static int ensure_bs_buf(tr_sw_ctx_t *enc, size_t needed) {
    if (needed <= enc->bs_cap) {
        return 0;
    }
    size_t cap = enc->bs_cap ? enc->bs_cap : (256U * 1024U);
    while (cap < needed) {
        if (cap > (SIZE_MAX >> 1)) {
            cap = needed;
            break;
        }
        cap <<= 1;
    }
    uint8_t *buf = (uint8_t *)realloc(enc->bs_buf, cap);
    if (!buf) {
        return -1;
    }
    enc->bs_buf = buf;
    enc->bs_cap = cap;
    return 0;
}

/* libx264 runtime loader and encoder */

static void x264_unload(tr_x264_lib_t *l) {
    if (l->so) {
        dlclose(l->so);
        l->so = NULL;
    }
    memset(l, 0, sizeof(*l));
}

static bool x264_load(tr_x264_lib_t *l) {
    static const char *const k_sonames[] = {
        "libx264.so",
        "libx264.so.165",
        "libx264.so.164",
        "libx264.so.163",
    };

    memset(l, 0, sizeof(*l));
    if ((g_sw_backend_mask & TR_SW_BACKEND_X264_BIT) == 0U) {
        return false;
    }

    for (size_t i = 0; i < sizeof(k_sonames) / sizeof(k_sonames[0]); i++) {
        l->so = dlopen(k_sonames[i], RTLD_LAZY | RTLD_LOCAL);
        if (l->so) {
            break;
        }
    }
    if (!l->so) {
        return false;
    }

    l->param_default_preset = (pfn_x264_param_default_preset)dlsym(l->so, "x264_param_default_preset");
    l->param_parse          = (pfn_x264_param_parse)dlsym(l->so, "x264_param_parse");
    l->param_apply_profile  = (pfn_x264_param_apply_profile)dlsym(l->so, "x264_param_apply_profile");
    l->picture_init         = (pfn_x264_picture_init)dlsym(l->so, "x264_picture_init");
    l->encoder_reconfig     = (pfn_x264_encoder_reconfig)dlsym(l->so, "x264_encoder_reconfig");
    l->encoder_encode       = (pfn_x264_encoder_encode)dlsym(l->so, "x264_encoder_encode");
    l->encoder_close        = (pfn_x264_encoder_close)dlsym(l->so, "x264_encoder_close");

    for (int build = 170; build >= 155; build--) {
        char sym[32];
        snprintf(sym, sizeof(sym), "x264_encoder_open_%d", build);
        l->encoder_open = (pfn_x264_encoder_open)dlsym(l->so, sym);
        if (l->encoder_open) {
            break;
        }
    }

    if (!l->param_default_preset || !l->param_parse || !l->param_apply_profile ||
        !l->picture_init || !l->encoder_open || !l->encoder_reconfig ||
        !l->encoder_encode || !l->encoder_close) {
        x264_unload(l);
        return false;
    }
    return true;
}

static void x264_apply_bitrate_params(tr_sw_ctx_t *enc, uint32_t bitrate_bps) {
    uint32_t kbps = bitrate_bps / 1000U;
    if (kbps < 200U) kbps = 200U;
    uint32_t vbv_buf = kbps / 2U;
    if (vbv_buf < 200U) vbv_buf = 200U;

    char br_str[32];
    char buf_str[32];
    snprintf(br_str, sizeof(br_str), "%u", kbps);
    snprintf(buf_str, sizeof(buf_str), "%u", vbv_buf);

    enc->x264_lib.param_parse(&enc->x264_param, "bitrate", br_str);
    enc->x264_lib.param_parse(&enc->x264_param, "vbv-maxrate", br_str);
    enc->x264_lib.param_parse(&enc->x264_param, "vbv-bufsize", buf_str);
}

static bool x264_init(tr_sw_ctx_t *enc, const tr_encoder_cfg_t *cfg) {
    if (!x264_load(&enc->x264_lib)) {
        return false;
    }

    memset(&enc->x264_param, 0, sizeof(enc->x264_param));
    if (enc->x264_lib.param_default_preset(&enc->x264_param, "ultrafast", "zerolatency") != 0) {
        x264_unload(&enc->x264_lib);
        return false;
    }

    enc->x264_param.head.i_width = (int)enc->width;
    enc->x264_param.head.i_height = (int)enc->height;
    enc->x264_param.head.i_csp = TR_X264_CSP_I420;
    enc->x264_param.head.i_bitdepth = 8;

    char fps_str[32];
    char thr_str[16];
    snprintf(fps_str, sizeof(fps_str), "%u/1", enc->fps);
    snprintf(thr_str, sizeof(thr_str), "%u", sw_thread_count());

    enc->x264_lib.param_parse(&enc->x264_param, "fps", fps_str);
    enc->x264_lib.param_parse(&enc->x264_param, "threads", thr_str);
    enc->x264_lib.param_parse(&enc->x264_param, "keyint", "infinite");
    enc->x264_lib.param_parse(&enc->x264_param, "scenecut", "0");
    enc->x264_lib.param_parse(&enc->x264_param, "bframes", "0");
    enc->x264_lib.param_parse(&enc->x264_param, "repeat-headers", "1");
    enc->x264_lib.param_parse(&enc->x264_param, "annexb", "1");
    enc->x264_lib.param_parse(&enc->x264_param, "aud", "0");
    enc->x264_lib.param_parse(&enc->x264_param, "vfr-input", "0");
    enc->x264_lib.param_parse(&enc->x264_param, "colorprim", "bt709");
    enc->x264_lib.param_parse(&enc->x264_param, "transfer", "iec61966-2-1");
    enc->x264_lib.param_parse(&enc->x264_param, "colormatrix", "bt709");
    enc->x264_lib.param_parse(&enc->x264_param, "range", "tv");
    enc->x264_lib.param_parse(&enc->x264_param, "log", "none");

    x264_apply_bitrate_params(enc, enc->bitrate_bps);

    const char *profile = "high";
    if (cfg->h264_profile_idc == 66) {
        profile = "baseline";
    } else if (cfg->h264_profile_idc == 77) {
        profile = "main";
    }
    enc->x264_lib.param_apply_profile(&enc->x264_param, profile);

    enc->x264 = enc->x264_lib.encoder_open(&enc->x264_param);
    if (!enc->x264) {
        x264_unload(&enc->x264_lib);
        return false;
    }

    enc->kind = TR_SW_KIND_X264;
    return true;
}

static int x264_encode_frame(tr_sw_ctx_t *enc, const tr_frame_t *frame, bool force_idr, double t0) {
    tr_x264_picture_t pic_in;
    tr_x264_picture_t pic_out;
    memset(&pic_in, 0, sizeof(pic_in));
    memset(&pic_out, 0, sizeof(pic_out));

    enc->x264_lib.picture_init(&pic_in);
    pic_in.i_type = force_idr ? TR_X264_TYPE_IDR : TR_X264_TYPE_AUTO;
    pic_in.i_pts = enc->frame_idx++;
    pic_in.img.i_csp = TR_X264_CSP_I420;
    pic_in.img.i_plane = 3;
    pic_in.img.i_stride[0] = (int)enc->y_stride;
    pic_in.img.i_stride[1] = (int)enc->uv_stride;
    pic_in.img.i_stride[2] = (int)enc->uv_stride;
    pic_in.img.plane[0] = enc->y_plane;
    pic_in.img.plane[1] = enc->u_plane;
    pic_in.img.plane[2] = enc->v_plane;

    tr_x264_nal_t *nals = NULL;
    int i_nal = 0;
    int fsize = enc->x264_lib.encoder_encode(enc->x264, &nals, &i_nal, &pic_in, &pic_out);
    if (fsize < 0) {
        return -1;
    }
    if (fsize == 0 || i_nal <= 0 || !nals) {
        return 0;
    }

    size_t total = 0;
    bool contiguous = true;
    const uint8_t *base = nals[0].p_payload;
    for (int i = 0; i < i_nal; i++) {
        if (nals[i].i_payload < 0 || !nals[i].p_payload) {
            return -1;
        }
        if (nals[i].p_payload != base + total) {
            contiguous = false;
        }
        total += (size_t)nals[i].i_payload;
    }

    const uint8_t *out_ptr = base;
    if (!contiguous) {
        if (ensure_bs_buf(enc, total) != 0) {
            return -1;
        }
        size_t off = 0;
        for (int i = 0; i < i_nal; i++) {
            memcpy(enc->bs_buf + off, nals[i].p_payload, (size_t)nals[i].i_payload);
            off += (size_t)nals[i].i_payload;
        }
        out_ptr = enc->bs_buf;
    }

    tr_encoded_pkt_t pkt;
    pkt.data = out_ptr;
    pkt.size = total;
    pkt.pts_us = frame->pts_us;
    pkt.is_keyframe = (pic_out.b_keyframe != 0) || (pic_out.i_type == TR_X264_TYPE_IDR);
    pkt.encode_ms = mono_ms() - t0;
    enc->on_pkt(&pkt, enc->userdata);
    return 0;
}

static int x264_set_bitrate(tr_sw_ctx_t *enc, uint32_t bitrate_bps) {
    x264_apply_bitrate_params(enc, bitrate_bps);
    return enc->x264_lib.encoder_reconfig(enc->x264, &enc->x264_param) == 0 ? 0 : -1;
}

/* libopenh264 runtime loader and encoder */

static void wels_unload(tr_wels_lib_t *l) {
    if (l->so) {
        dlclose(l->so);
        l->so = NULL;
    }
    memset(l, 0, sizeof(*l));
}

static bool wels_load(tr_wels_lib_t *l) {
    static const char *const k_sonames[] = {
        "libopenh264.so",
        "libopenh264.so.8",
        "libopenh264.so.7",
        "libopenh264.so.6",
    };

    memset(l, 0, sizeof(*l));
    if ((g_sw_backend_mask & TR_SW_BACKEND_OPENH264_BIT) == 0U) {
        return false;
    }

    for (size_t i = 0; i < sizeof(k_sonames) / sizeof(k_sonames[0]); i++) {
        l->so = dlopen(k_sonames[i], RTLD_LAZY | RTLD_LOCAL);
        if (l->so) {
            break;
        }
    }
    if (!l->so) {
        return false;
    }

    l->create_encoder  = (pfn_wels_create_encoder)dlsym(l->so, "WelsCreateSVCEncoder");
    l->destroy_encoder = (pfn_wels_destroy_encoder)dlsym(l->so, "WelsDestroySVCEncoder");
    if (!l->create_encoder || !l->destroy_encoder) {
        wels_unload(l);
        return false;
    }

    tr_wels_version_t ver;
    memset(&ver, 0, sizeof(ver));
    pfn_wels_get_codec_version_ex get_ver_ex =
        (pfn_wels_get_codec_version_ex)dlsym(l->so, "WelsGetCodecVersionEx");
    if (get_ver_ex) {
        get_ver_ex(&ver);
        l->has_psnr_field = tr_wels_version_has_psnr(ver.uMajor, ver.uMinor);
    } else {
        pfn_wels_get_codec_version get_ver =
            (pfn_wels_get_codec_version)dlsym(l->so, "WelsGetCodecVersion");
        if (get_ver) {
            ver = get_ver();
            l->has_psnr_field = tr_wels_version_has_psnr(ver.uMajor, ver.uMinor);
        } else {
            l->has_psnr_field = false;
        }
    }
    return true;
}

static bool wels_init(tr_sw_ctx_t *enc, const tr_encoder_cfg_t *cfg) {
    if (!wels_load(&enc->wels_lib)) {
        return false;
    }

    tr_wels_encoder_t *wels = NULL;
    if (enc->wels_lib.create_encoder(&wels) != 0 || !wels || !*wels) {
        wels_unload(&enc->wels_lib);
        return false;
    }

    int trace_level = TR_WELS_LOG_QUIET;
    (*wels)->SetOption(wels, TR_WELS_OPT_TRACE_LEVEL, &trace_level);

    tr_wels_param_buf_t pbuf;
    memset(&pbuf, 0, sizeof(pbuf));
    if ((*wels)->GetDefaultParams(wels, &pbuf.ext) != 0) {
        enc->wels_lib.destroy_encoder(wels);
        wels_unload(&enc->wels_lib);
        return false;
    }

    tr_wels_enc_param_ext_t *p = &pbuf.ext;
    p->iUsageType = TR_WELS_USAGE_CAMERA_REAL_TIME;
    p->iPicWidth = (int)enc->width;
    p->iPicHeight = (int)enc->height;
    p->iTargetBitrate = (int)enc->bitrate_bps;
    p->iMaxBitrate = (int)enc->bitrate_bps;
    p->iRCMode = TR_WELS_RC_BITRATE_MODE;
    p->fMaxFrameRate = (float)enc->fps;
    p->iTemporalLayerNum = 1;
    p->iSpatialLayerNum = 1;
    p->iComplexityMode = TR_WELS_COMPLEXITY_LOW;
    p->uiIntraPeriod = 0;
    p->eSpsPpsIdStrategy = TR_WELS_SPS_PPS_CONSTANT_ID;
    p->bPrefixNalAddingCtrl = false;
    p->bEnableSSEI = false;
    p->bEnableFrameSkip = false;
    p->iEntropyCodingModeFlag = (cfg->h264_profile_idc == 66) ? 0 : 1;
    p->iMultipleThreadIdc = (unsigned short)sw_thread_count();
    p->bEnableDenoise = false;
    p->bEnableBackgroundDetection = false;
    p->bEnableAdaptiveQuant = false;
    p->bEnableFrameCroppingFlag = true;
    p->bEnableSceneChangeDetect = false;

    tr_wels_spatial_layer_t *sl = &p->sSpatialLayers[0];
    sl->iVideoWidth = (int)enc->width;
    sl->iVideoHeight = (int)enc->height;
    sl->fFrameRate = (float)enc->fps;
    sl->iSpatialBitrate = (int)enc->bitrate_bps;
    sl->iMaxSpatialBitrate = (int)enc->bitrate_bps;
    sl->uiProfileIdc = (cfg->h264_profile_idc == 66 || cfg->h264_profile_idc == 77 ||
                        cfg->h264_profile_idc == 100)
                           ? (int)cfg->h264_profile_idc
                           : 100;
    sl->uiLevelIdc = 0;
    sl->sSliceArgument.uiSliceMode = TR_WELS_SM_SINGLE_SLICE;
    sl->bVideoSignalTypePresent = true;
    sl->uiVideoFormat = 5;
    sl->bFullRange = false;
    sl->bColorDescriptionPresent = true;
    sl->uiColorPrimaries = 1;
    sl->uiTransferCharacteristics = 13;
    sl->uiColorMatrix = 1;

    if ((*wels)->InitializeExt(wels, p) != 0) {
        p->iEntropyCodingModeFlag = 0;
        sl->uiProfileIdc = 66;
        if ((*wels)->InitializeExt(wels, p) != 0) {
            enc->wels_lib.destroy_encoder(wels);
            wels_unload(&enc->wels_lib);
            return false;
        }
    }

    int fmt = TR_WELS_VIDEO_FORMAT_I420;
    (*wels)->SetOption(wels, TR_WELS_OPT_DATAFORMAT, &fmt);

    enc->wels = wels;
    enc->kind = TR_SW_KIND_OPENH264;
    return true;
}

static void wels_read_bs_header(const tr_wels_frame_bs_buf_t *bs, bool has_psnr,
                                int *layer_num, int *frame_type) {
    if (has_psnr) {
        *layer_num = bs->v24.iLayerNum;
        *frame_type = bs->v24.eFrameType;
    } else {
        *layer_num = bs->v23.iLayerNum;
        *frame_type = bs->v23.eFrameType;
    }
}

static void wels_read_bs_layer(const tr_wels_frame_bs_buf_t *bs, bool has_psnr, int idx,
                               int *nal_count, const int **nal_lens, const uint8_t **buf) {
    if (has_psnr) {
        *nal_count = bs->v24.sLayerInfo[idx].iNalCount;
        *nal_lens = bs->v24.sLayerInfo[idx].pNalLengthInByte;
        *buf = bs->v24.sLayerInfo[idx].pBsBuf;
    } else {
        *nal_count = bs->v23.sLayerInfo[idx].iNalCount;
        *nal_lens = bs->v23.sLayerInfo[idx].pNalLengthInByte;
        *buf = bs->v23.sLayerInfo[idx].pBsBuf;
    }
}

static int wels_encode_frame(tr_sw_ctx_t *enc, const tr_frame_t *frame, bool force_idr, double t0) {
    if (force_idr) {
        (*enc->wels)->ForceIntraFrame(enc->wels, true, -1);
    }

    tr_wels_src_pic_t src;
    memset(&src, 0, sizeof(src));
    src.iColorFormat = TR_WELS_VIDEO_FORMAT_I420;
    src.iPicWidth = (int)enc->width;
    src.iPicHeight = (int)enc->height;
    src.iStride[0] = (int)enc->y_stride;
    src.iStride[1] = (int)enc->uv_stride;
    src.iStride[2] = (int)enc->uv_stride;
    src.pData[0] = enc->y_plane;
    src.pData[1] = enc->u_plane;
    src.pData[2] = enc->v_plane;
    src.uiTimeStamp = (long long)(frame->pts_us / 1000LL);

    tr_wels_frame_bs_buf_t bs;
    memset(&bs, 0, sizeof(bs));
    if ((*enc->wels)->EncodeFrame(enc->wels, &src, &bs) != 0) {
        return -1;
    }

    const bool has_psnr = enc->wels_lib.has_psnr_field;
    int layer_num = 0;
    int frame_type = TR_WELS_FRAME_INVALID;
    wels_read_bs_header(&bs, has_psnr, &layer_num, &frame_type);

    if (frame_type == TR_WELS_FRAME_SKIP || frame_type == TR_WELS_FRAME_INVALID ||
        layer_num <= 0) {
        return 0;
    }

    size_t total = 0;
    for (int l = 0; l < layer_num && l < TR_WELS_MAX_LAYER_NUM_OF_FRAME; l++) {
        int nal_count = 0;
        const int *nal_lens = NULL;
        const uint8_t *lbuf = NULL;
        wels_read_bs_layer(&bs, has_psnr, l, &nal_count, &nal_lens, &lbuf);
        for (int n = 0; n < nal_count; n++) {
            if (nal_lens && nal_lens[n] > 0) {
                total += (size_t)nal_lens[n];
            }
        }
    }
    if (total == 0) {
        return 0;
    }

    const uint8_t *out_ptr = NULL;
    int first_nal_count = 0;
    const int *first_nal_lens = NULL;
    const uint8_t *first_buf = NULL;
    wels_read_bs_layer(&bs, has_psnr, 0, &first_nal_count, &first_nal_lens, &first_buf);

    if (layer_num == 1 && first_buf) {
        out_ptr = first_buf;
    } else {
        if (ensure_bs_buf(enc, total) != 0) {
            return -1;
        }
        size_t off = 0;
        for (int l = 0; l < layer_num && l < TR_WELS_MAX_LAYER_NUM_OF_FRAME; l++) {
            int nal_count = 0;
            const int *nal_lens = NULL;
            const uint8_t *lbuf = NULL;
            wels_read_bs_layer(&bs, has_psnr, l, &nal_count, &nal_lens, &lbuf);
            size_t layer_bytes = 0;
            for (int n = 0; n < nal_count; n++) {
                if (nal_lens && nal_lens[n] > 0) {
                    layer_bytes += (size_t)nal_lens[n];
                }
            }
            if (layer_bytes > 0 && lbuf) {
                memcpy(enc->bs_buf + off, lbuf, layer_bytes);
                off += layer_bytes;
            }
        }
        out_ptr = enc->bs_buf;
    }

    tr_encoded_pkt_t pkt;
    pkt.data = out_ptr;
    pkt.size = total;
    pkt.pts_us = frame->pts_us;
    pkt.is_keyframe = (frame_type == TR_WELS_FRAME_IDR || frame_type == TR_WELS_FRAME_I);
    pkt.encode_ms = mono_ms() - t0;
    enc->on_pkt(&pkt, enc->userdata);
    return 0;
}

static int wels_set_bitrate(tr_sw_ctx_t *enc, uint32_t prev_bps, uint32_t bitrate_bps) {
    tr_wels_bitrate_info_t bi;
    bi.iLayer = TR_WELS_SPATIAL_LAYER_0;
    bi.iBitrate = (int)bitrate_bps;
    int r1, r2;
    if (bitrate_bps >= prev_bps) {
        r1 = (*enc->wels)->SetOption(enc->wels, TR_WELS_OPT_MAX_BITRATE, &bi);
        r2 = (*enc->wels)->SetOption(enc->wels, TR_WELS_OPT_BITRATE, &bi);
    } else {
        r1 = (*enc->wels)->SetOption(enc->wels, TR_WELS_OPT_BITRATE, &bi);
        r2 = (*enc->wels)->SetOption(enc->wels, TR_WELS_OPT_MAX_BITRATE, &bi);
    }
    return (r1 == 0 && r2 == 0) ? 0 : -1;
}

/* Public backend entrypoints wired into tr_encoder.c */

void tr_sw_destroy(void *ctx) {
    tr_sw_ctx_t *enc = (tr_sw_ctx_t *)ctx;
    if (!enc) {
        return;
    }
    if (enc->x264) {
        enc->x264_lib.encoder_close(enc->x264);
        enc->x264 = NULL;
    }
    x264_unload(&enc->x264_lib);

    if (enc->wels) {
        (*enc->wels)->Uninitialize(enc->wels);
        enc->wels_lib.destroy_encoder(enc->wels);
        enc->wels = NULL;
    }
    wels_unload(&enc->wels_lib);

    free(enc->i420_buf);
    free(enc->bs_buf);
    free(enc);
}

void *tr_sw_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata) {
    if (!cfg || !on_pkt || cfg->codec != TR_CODEC_H264 || cfg->width == 0 || cfg->height == 0) {
        return NULL;
    }

    tr_sw_ctx_t *enc = (tr_sw_ctx_t *)calloc(1, sizeof(*enc));
    if (!enc) {
        return NULL;
    }

    enc->on_pkt = on_pkt;
    enc->userdata = userdata;
    enc->width = (cfg->width > 1U) ? (cfg->width & ~1U) : 2U;
    enc->height = (cfg->height > 1U) ? (cfg->height & ~1U) : 2U;
    enc->fps = (cfg->fps > 0U && cfg->fps <= 240U) ? cfg->fps : 60U;
    enc->bitrate_bps = clamp_bitrate_bps(cfg->bitrate_bps ? cfg->bitrate_bps : 4000000U);

    if (ensure_i420_planes(enc, enc->width, enc->height) != 0 ||
        ensure_bs_buf(enc, 256U * 1024U) != 0) {
        tr_sw_destroy(enc);
        return NULL;
    }

    if (x264_init(enc, cfg)) {
        return enc;
    }
    if (wels_init(enc, cfg)) {
        return enc;
    }

    tr_sw_destroy(enc);
    return NULL;
}

int tr_sw_encode(void *ctx, const tr_frame_t *frame, bool force_idr) {
    tr_sw_ctx_t *enc = (tr_sw_ctx_t *)ctx;
    if (!enc || !frame) {
        return -1;
    }

    double t0 = mono_ms();
    if (tr_sw_frame_to_i420(frame, enc->width, enc->height,
                            enc->y_plane, enc->y_stride,
                            enc->u_plane, enc->v_plane, enc->uv_stride) != 0) {
        return -1;
    }

    if (enc->kind == TR_SW_KIND_X264) {
        return x264_encode_frame(enc, frame, force_idr, t0);
    }
    if (enc->kind == TR_SW_KIND_OPENH264) {
        return wels_encode_frame(enc, frame, force_idr, t0);
    }
    return -1;
}

int tr_sw_set_bitrate(void *ctx, uint32_t bitrate_bps) {
    tr_sw_ctx_t *enc = (tr_sw_ctx_t *)ctx;
    if (!enc) {
        return -1;
    }

    uint32_t prev = enc->bitrate_bps;
    uint32_t clamped = clamp_bitrate_bps(bitrate_bps);
    enc->bitrate_bps = clamped;
    if (enc->kind == TR_SW_KIND_X264 && enc->x264) {
        return x264_set_bitrate(enc, clamped);
    }
    if (enc->kind == TR_SW_KIND_OPENH264 && enc->wels) {
        return wels_set_bitrate(enc, prev, clamped);
    }
    return -1;
}

const char *tr_sw_backend_name(const void *ctx) {
    const tr_sw_ctx_t *enc = (const tr_sw_ctx_t *)ctx;
    if (!enc) {
        return "sw_h264";
    }
    if (enc->kind == TR_SW_KIND_X264) {
        return "sw_x264";
    }
    if (enc->kind == TR_SW_KIND_OPENH264) {
        return "sw_openh264";
    }
    return "sw_h264";
}

bool tr_sw_supports_hevc(void) {
    return false;
}

bool tr_sw_probe(bool *has_h264, bool *has_hevc, char *vendor_out, size_t vendor_cap) {
    if (has_h264) *has_h264 = false;
    if (has_hevc) *has_hevc = false;
    if (vendor_out && vendor_cap > 0) vendor_out[0] = '\0';

    tr_x264_lib_t x264_lib;
    if (x264_load(&x264_lib)) {
        x264_unload(&x264_lib);
        if (has_h264) *has_h264 = true;
        if (vendor_out && vendor_cap > 0) snprintf(vendor_out, vendor_cap, "x264");
        return true;
    }

    tr_wels_lib_t wels_lib;
    if (wels_load(&wels_lib)) {
        wels_unload(&wels_lib);
        if (has_h264) *has_h264 = true;
        if (vendor_out && vendor_cap > 0) snprintf(vendor_out, vendor_cap, "openh264");
        return true;
    }

    return false;
}
