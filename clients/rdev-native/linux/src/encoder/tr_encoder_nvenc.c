#include "tr_encoder_nvenc_internal.h"
static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int register_cuda_input(tr_nvenc_ctx_t *enc, NV_ENC_BUFFER_FORMAT fmt) {
    if (enc->reg_res) {
        enc->libs.fn.nvEncUnregisterResource(enc->nv_enc, enc->reg_res);
        enc->reg_res = NULL;
    }

    NV_ENC_REGISTER_RESOURCE reg;
    memset(&reg, 0, sizeof(reg));
    reg.version            = NV_ENC_REGISTER_RESOURCE_VER;
    reg.resourceType       = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
    reg.width              = enc->width;
    reg.height             = enc->height;
    reg.pitch              = (uint32_t)enc->cu_pitch;
    reg.resourceToRegister = (void *)(uintptr_t)enc->cu_buf;
    reg.bufferFormat       = fmt;
    reg.bufferUsage        = NV_ENC_INPUT_IMAGE;

    NVENCSTATUS st = enc->libs.fn.nvEncRegisterResource(enc->nv_enc, &reg);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncRegisterResource failed: %d\n", (int)st);
        return -1;
    }
    enc->reg_res = reg.registeredResource;
    enc->buf_fmt = fmt;
    return 0;
}

static uint32_t compute_vbv_bits(uint32_t bitrate_bps) {
    uint32_t vbv = bitrate_bps / 4U;
    if (vbv < 65536U) {
        vbv = 65536U;
    }
    return vbv;
}

void tr_nvenc_destroy(void *ctx_ptr) {
    tr_nvenc_ctx_t *enc = (tr_nvenc_ctx_t *)ctx_ptr;
    if (!enc) {
        return;
    }

    pthread_mutex_lock(&enc->lock);
    if (enc->cu_ctx) {
        enc->libs.cuCtxPushCurrent(enc->cu_ctx);
    }

    if (enc->nv_enc) {
        if (enc->reg_res) {
            enc->libs.fn.nvEncUnregisterResource(enc->nv_enc, enc->reg_res);
            enc->reg_res = NULL;
        }
        if (enc->bitstream_buf) {
            enc->libs.fn.nvEncDestroyBitstreamBuffer(enc->nv_enc, enc->bitstream_buf);
            enc->bitstream_buf = NULL;
        }
        enc->libs.fn.nvEncDestroyEncoder(enc->nv_enc);
        enc->nv_enc = NULL;
    }

    if (enc->cu_buf) {
        enc->libs.cuMemFree(enc->cu_buf);
        enc->cu_buf = 0;
    }

    if (enc->cu_ctx) {
        CUcontext popped = NULL;
        enc->libs.cuCtxPopCurrent(&popped);
        enc->libs.cuCtxDestroy(enc->cu_ctx);
        enc->cu_ctx = NULL;
    }

    free(enc->scale_buf);
    enc->scale_buf = NULL;
    enc->scale_buf_size = 0;

    tr_nvenc_unload_libs(&enc->libs);
    pthread_mutex_unlock(&enc->lock);
    pthread_mutex_destroy(&enc->lock);
    free(enc);
}

void *tr_nvenc_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata) {
    if (!cfg || !on_pkt || cfg->width == 0 || cfg->height == 0) {
        return NULL;
    }

    tr_nvenc_ctx_t *enc = (tr_nvenc_ctx_t *)calloc(1, sizeof(*enc));
    if (!enc) {
        return NULL;
    }
    pthread_mutex_init(&enc->lock, NULL);

    enc->codec       = cfg->codec;
    enc->width       = cfg->width;
    enc->height      = cfg->height;
    enc->fps         = cfg->fps > 0 ? cfg->fps : 60U;
    enc->bitrate_bps = cfg->bitrate_bps > 0 ? cfg->bitrate_bps : 8000000U;
    enc->on_pkt      = on_pkt;
    enc->userdata    = userdata;
    enc->first_frame = true;
    snprintf(enc->backend_tag, sizeof(enc->backend_tag), "%s",
             cfg->codec == TR_CODEC_HEVC ? "nvenc_hevc" : "nvenc_h264");

    if (!tr_nvenc_load_libs(&enc->libs)) {
        tr_nvenc_destroy(enc);
        return NULL;
    }

    if (enc->libs.cuInit(0) != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc] cuInit failed\n");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    int dev_count = 0;
    if (enc->libs.cuDeviceGetCount(&dev_count) != CUDA_SUCCESS || dev_count <= 0) {
        fprintf(stderr, "[nvenc] no CUDA devices found\n");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    CUdevice dev = 0;
    if (enc->libs.cuDeviceGet(&dev, 0) != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc] cuDeviceGet(0) failed\n");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    if (enc->libs.cuCtxCreate(&enc->cu_ctx, 0, dev) != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc] cuCtxCreate failed\n");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    /* Open NVENC session */
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS sess;
    memset(&sess, 0, sizeof(sess));
    sess.version    = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    sess.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    sess.device     = enc->cu_ctx;
    sess.apiVersion = NVENCAPI_VERSION;

    NVENCSTATUS st = enc->libs.fn.nvEncOpenEncodeSessionEx(&sess, &enc->nv_enc);
    if (st != NV_ENC_SUCCESS || !enc->nv_enc) {
        fprintf(stderr, "[nvenc] nvEncOpenEncodeSessionEx failed: %d\n", (int)st);
        tr_nvenc_destroy(enc);
        return NULL;
    }

    NV_ENC_GUID codec_guid = (cfg->codec == TR_CODEC_HEVC)
        ? NV_ENC_CODEC_HEVC_GUID
        : NV_ENC_CODEC_H264_GUID;

    if (!tr_nvenc_codec_guid_supported(&enc->libs, enc->nv_enc, &codec_guid)) {
        fprintf(stderr, "[nvenc] requested codec (%s) not supported by GPU\n", enc->backend_tag);
        tr_nvenc_destroy(enc);
        return NULL;
    }

    /* Fetch ultra-low-latency preset config (P1, fallback P2) */
    NV_ENC_GUID preset_guid = NV_ENC_PRESET_P1_GUID;
    NV_ENC_PRESET_CONFIG preset_cfg;
    memset(&preset_cfg, 0, sizeof(preset_cfg));
    preset_cfg.version           = NV_ENC_PRESET_CONFIG_VER;
    preset_cfg.presetCfg.version = NV_ENC_CONFIG_VER;

    st = enc->libs.fn.nvEncGetEncodePresetConfigEx(
        enc->nv_enc, codec_guid, preset_guid,
        NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset_cfg);
    if (st != NV_ENC_SUCCESS) {
        preset_guid = NV_ENC_PRESET_P2_GUID;
        memset(&preset_cfg, 0, sizeof(preset_cfg));
        preset_cfg.version           = NV_ENC_PRESET_CONFIG_VER;
        preset_cfg.presetCfg.version = NV_ENC_CONFIG_VER;
        st = enc->libs.fn.nvEncGetEncodePresetConfigEx(
            enc->nv_enc, codec_guid, preset_guid,
            NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset_cfg);
        if (st != NV_ENC_SUCCESS) {
            fprintf(stderr, "[nvenc] nvEncGetEncodePresetConfigEx failed: %d\n", (int)st);
            tr_nvenc_destroy(enc);
            return NULL;
        }
    }

    enc->enc_cfg                  = preset_cfg.presetCfg;
    enc->enc_cfg.version          = NV_ENC_CONFIG_VER;
    enc->enc_cfg.gopLength        = NVENC_INFINITE_GOPLENGTH;
    enc->enc_cfg.frameIntervalP   = 1; /* 0 B-frames (IPP) */
    enc->enc_cfg.frameFieldMode   = NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;

    /* Rate control: CBR ultra-low-latency */
    uint32_t vbv = compute_vbv_bits(enc->bitrate_bps);
    enc->enc_cfg.rcParams.version               = NV_ENC_RC_PARAMS_VER;
    enc->enc_cfg.rcParams.rateControlMode       = NV_ENC_PARAMS_RC_CBR;
    enc->enc_cfg.rcParams.averageBitRate        = enc->bitrate_bps;
    enc->enc_cfg.rcParams.maxBitRate            = enc->bitrate_bps;
    enc->enc_cfg.rcParams.vbvBufferSize         = vbv;
    enc->enc_cfg.rcParams.vbvInitialDelay       = vbv;
    enc->enc_cfg.rcParams.zeroReorderDelay      = 1;
    enc->enc_cfg.rcParams.enableLookahead       = 0;
    enc->enc_cfg.rcParams.multiPass             = NV_ENC_MULTI_PASS_DISABLED;
    enc->enc_cfg.rcParams.lowDelayKeyFrameScale = 1;

    if (cfg->codec == TR_CODEC_HEVC) {
        enc->enc_cfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;
        NV_ENC_CONFIG_HEVC *hevc = &enc->enc_cfg.encodeCodecConfig.hevcConfig;
        hevc->level               = NV_ENC_LEVEL_AUTOSELECT;
        hevc->idrPeriod           = NVENC_INFINITE_GOPLENGTH;
        hevc->repeatSPSPPS        = 1;
        hevc->disableSPSPPS       = 0;
        hevc->chromaFormatIDC     = 1; /* YUV 4:2:0 */
        hevc->pixelBitDepthMinus8 = 0; /* 8-bit */
        hevc->sliceMode           = 0;
        hevc->sliceModeData       = 0;
        hevc->hevcVUIParameters.videoSignalTypePresentFlag   = 1;
        hevc->hevcVUIParameters.videoFormat                  = 5;
        hevc->hevcVUIParameters.videoFullRangeFlag           = 0;
        hevc->hevcVUIParameters.colourDescriptionPresentFlag = 1;
        hevc->hevcVUIParameters.colourPrimaries              = 1; /* BT.709 */
        hevc->hevcVUIParameters.transferCharacteristics      = 13; /* sRGB */
        hevc->hevcVUIParameters.colourMatrix                 = 1; /* BT.709 */
    } else {
        if (cfg->h264_profile_idc == 66) {
            enc->enc_cfg.profileGUID = NV_ENC_H264_PROFILE_BASELINE_GUID;
        } else if (cfg->h264_profile_idc == 77) {
            enc->enc_cfg.profileGUID = NV_ENC_H264_PROFILE_MAIN_GUID;
        } else if (cfg->h264_profile_idc == 100 && (cfg->h264_profile_iop & 0x80U)) {
            enc->enc_cfg.profileGUID = NV_ENC_H264_PROFILE_CONSTRAINED_HIGH_GUID;
        } else {
            enc->enc_cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
        }

        NV_ENC_CONFIG_H264 *h264 = &enc->enc_cfg.encodeCodecConfig.h264Config;
        h264->level             = NV_ENC_LEVEL_AUTOSELECT;
        h264->idrPeriod         = NVENC_INFINITE_GOPLENGTH;
        h264->repeatSPSPPS      = 1;
        h264->disableSPSPPS     = 0;
        h264->chromaFormatIDC   = 1; /* YUV 4:2:0 */
        h264->sliceMode         = 0;
        h264->sliceModeData     = 0;
        h264->entropyCodingMode = (cfg->h264_profile_idc == 66)
            ? NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC
            : NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
        h264->h264VUIParameters.videoSignalTypePresentFlag   = 1;
        h264->h264VUIParameters.videoFormat                  = 5;
        h264->h264VUIParameters.videoFullRangeFlag           = 0;
        h264->h264VUIParameters.colourDescriptionPresentFlag = 1;
        h264->h264VUIParameters.colourPrimaries              = 1; /* BT.709 */
        h264->h264VUIParameters.transferCharacteristics      = 13; /* sRGB */
        h264->h264VUIParameters.colourMatrix                 = 1; /* BT.709 */
    }

    memset(&enc->init_params, 0, sizeof(enc->init_params));
    enc->init_params.version           = NV_ENC_INITIALIZE_PARAMS_VER;
    enc->init_params.encodeGUID        = codec_guid;
    enc->init_params.presetGUID        = preset_guid;
    enc->init_params.encodeWidth       = enc->width;
    enc->init_params.encodeHeight      = enc->height;
    enc->init_params.darWidth          = enc->width;
    enc->init_params.darHeight         = enc->height;
    enc->init_params.frameRateNum      = enc->fps;
    enc->init_params.frameRateDen      = 1;
    enc->init_params.enableEncodeAsync = 0;
    enc->init_params.enablePTD         = 1;
    enc->init_params.encodeConfig      = &enc->enc_cfg;
    enc->init_params.maxEncodeWidth    = enc->width;
    enc->init_params.maxEncodeHeight   = enc->height;
    enc->init_params.tuningInfo        = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;

    st = enc->libs.fn.nvEncInitializeEncoder(enc->nv_enc, &enc->init_params);
    if (st != NV_ENC_SUCCESS) {
        const char *err = enc->libs.fn.nvEncGetLastErrorString
            ? enc->libs.fn.nvEncGetLastErrorString(enc->nv_enc)
            : "unknown";
        fprintf(stderr, "[nvenc] nvEncInitializeEncoder failed: %d (%s)\n", (int)st, err ? err : "");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    /* Allocate pitched CUDA device buffer for native ARGB/ABGR hardware CSC */
    if (enc->libs.cuMemAllocPitch(&enc->cu_buf, &enc->cu_pitch,
                                  (size_t)enc->width * 4U, (size_t)enc->height, 16U) != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc] cuMemAllocPitch failed\n");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    if (register_cuda_input(enc, NV_ENC_BUFFER_FORMAT_ARGB) != 0) {
        tr_nvenc_destroy(enc);
        return NULL;
    }

    NV_ENC_CREATE_BITSTREAM_BUFFER bs;
    memset(&bs, 0, sizeof(bs));
    bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    st = enc->libs.fn.nvEncCreateBitstreamBuffer(enc->nv_enc, &bs);
    if (st != NV_ENC_SUCCESS || !bs.bitstreamBuffer) {
        fprintf(stderr, "[nvenc] nvEncCreateBitstreamBuffer failed: %d\n", (int)st);
        tr_nvenc_destroy(enc);
        return NULL;
    }
    enc->bitstream_buf = bs.bitstreamBuffer;

    /* Pop CUDA context from creating thread */
    CUcontext popped = NULL;
    enc->libs.cuCtxPopCurrent(&popped);
    return enc;
}

static void scale_rgb32_bilinear(const uint8_t *src, uint32_t src_stride,
                                 uint32_t src_w, uint32_t src_h,
                                 uint8_t *dst, uint32_t dst_w, uint32_t dst_h) {
    for (uint32_t dy = 0; dy < dst_h; ++dy) {
        int64_t num_y = (2LL * (int64_t)dy + 1) * (int64_t)src_h - (int64_t)dst_h;
        if (num_y < 0) num_y = 0;
        int64_t max_y = 2LL * (int64_t)(src_h - 1U) * (int64_t)dst_h;
        if (num_y > max_y) num_y = max_y;
        int64_t pos_y = (num_y << 8) / (2LL * (int64_t)dst_h);
        uint32_t y0 = (uint32_t)(pos_y >> 8);
        uint32_t y1 = (y0 + 1U < src_h) ? (y0 + 1U) : (src_h - 1U);
        int wy = (int)(pos_y & 0xFF);
        int inv_wy = 256 - wy;

        const uint8_t *row0 = src + (size_t)y0 * src_stride;
        const uint8_t *row1 = src + (size_t)y1 * src_stride;
        uint8_t *out_row = dst + (size_t)dy * (size_t)dst_w * 4U;

        for (uint32_t dx = 0; dx < dst_w; ++dx) {
            int64_t num_x = (2LL * (int64_t)dx + 1) * (int64_t)src_w - (int64_t)dst_w;
            if (num_x < 0) num_x = 0;
            int64_t max_x = 2LL * (int64_t)(src_w - 1U) * (int64_t)dst_w;
            if (num_x > max_x) num_x = max_x;
            int64_t pos_x = (num_x << 8) / (2LL * (int64_t)dst_w);
            uint32_t x0 = (uint32_t)(pos_x >> 8);
            uint32_t x1 = (x0 + 1U < src_w) ? (x0 + 1U) : (src_w - 1U);
            int wx = (int)(pos_x & 0xFF);
            int inv_wx = 256 - wx;

            const uint8_t *p00 = row0 + (size_t)x0 * 4U;
            const uint8_t *p01 = row0 + (size_t)x1 * 4U;
            const uint8_t *p10 = row1 + (size_t)x0 * 4U;
            const uint8_t *p11 = row1 + (size_t)x1 * 4U;
            uint8_t *out = out_row + (size_t)dx * 4U;
            for (int c = 0; c < 3; ++c) {
                int top = p00[c] * inv_wx + p01[c] * wx;
                int bot = p10[c] * inv_wx + p11[c] * wx;
                out[c] = (uint8_t)((top * inv_wy + bot * wy + 32768) >> 16);
            }
            out[3] = 255;
        }
    }
}

int tr_nvenc_encode(void *ctx_ptr, const tr_frame_t *frame, bool force_idr) {
    tr_nvenc_ctx_t *enc = (tr_nvenc_ctx_t *)ctx_ptr;
    if (!enc || !frame || frame->is_dmabuf || !frame->shm_data ||
        frame->width == 0 || frame->height == 0) {
        return -1;
    }

    pthread_mutex_lock(&enc->lock);
    if (enc->libs.cuCtxPushCurrent(enc->cu_ctx) != CUDA_SUCCESS) {
        pthread_mutex_unlock(&enc->lock);
        return -1;
    }

    int rc = -1;
    NV_ENC_INPUT_PTR mapped_input = NULL;
    bool bs_locked = false;

    NV_ENC_BUFFER_FORMAT want_fmt = (frame->drm_format == TR_DRM_FORMAT_ABGR8888 ||
                                     frame->drm_format == TR_DRM_FORMAT_XBGR8888)
        ? NV_ENC_BUFFER_FORMAT_ABGR
        : NV_ENC_BUFFER_FORMAT_ARGB;

    if (want_fmt != enc->buf_fmt) {
        if (register_cuda_input(enc, want_fmt) != 0) {
            goto done;
        }
    }

    double t0 = mono_ms();

    const uint8_t *upload_ptr = frame->shm_data;
    size_t upload_pitch = frame->stride ? (size_t)frame->stride : (size_t)frame->width * 4U;
    if (frame->width != enc->width || frame->height != enc->height) {
        size_t need = (size_t)enc->width * (size_t)enc->height * 4U;
        if (enc->scale_buf_size < need) {
            uint8_t *buf = (uint8_t *)realloc(enc->scale_buf, need);
            if (!buf) {
                goto done;
            }
            enc->scale_buf = buf;
            enc->scale_buf_size = need;
        }
        scale_rgb32_bilinear(frame->shm_data, (uint32_t)upload_pitch,
                             frame->width, frame->height,
                             enc->scale_buf, enc->width, enc->height);
        upload_ptr = enc->scale_buf;
        upload_pitch = (size_t)enc->width * 4U;
    }

    /* Upload host SHM pixels to CUDA device buffer (default stream orders before NVENC) */
    CUDA_MEMCPY2D cp;
    memset(&cp, 0, sizeof(cp));
    cp.srcMemoryType = CU_MEMORYTYPE_HOST;
    cp.srcHost       = upload_ptr;
    cp.srcPitch      = upload_pitch;
    cp.dstMemoryType = CU_MEMORYTYPE_DEVICE;
    cp.dstDevice     = enc->cu_buf;
    cp.dstPitch      = enc->cu_pitch;
    cp.WidthInBytes  = (size_t)enc->width * 4U;
    cp.Height        = (size_t)enc->height;

    CUresult cu_rc = enc->libs.cuMemcpy2DAsync
        ? enc->libs.cuMemcpy2DAsync(&cp, NULL)
        : enc->libs.cuMemcpy2D(&cp);
    if (cu_rc != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc] cuMemcpy2D failed: %d\n", (int)cu_rc);
        goto done;
    }

    /* Map CUDA device resource for NVENC */
    NV_ENC_MAP_INPUT_RESOURCE map;
    memset(&map, 0, sizeof(map));
    map.version            = NV_ENC_MAP_INPUT_RESOURCE_VER;
    map.registeredResource = enc->reg_res;

    NVENCSTATUS st = enc->libs.fn.nvEncMapInputResource(enc->nv_enc, &map);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncMapInputResource failed: %d\n", (int)st);
        goto done;
    }
    mapped_input = map.mappedResource;

    /* Encode picture */
    NV_ENC_PIC_PARAMS pic;
    memset(&pic, 0, sizeof(pic));
    pic.version         = NV_ENC_PIC_PARAMS_VER;
    pic.inputWidth      = enc->width;
    pic.inputHeight     = enc->height;
    pic.inputPitch      = (uint32_t)enc->cu_pitch;
    pic.inputBuffer     = mapped_input;
    pic.outputBitstream = enc->bitstream_buf;
    pic.bufferFmt       = map.mappedBufferFmt;
    pic.pictureStruct   = NV_ENC_PIC_STRUCT_FRAME;
    pic.inputTimeStamp  = (uint64_t)frame->pts_us;
    pic.frameIdx        = enc->frame_idx++;

    if (force_idr || enc->first_frame) {
        pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    }

    st = enc->libs.fn.nvEncEncodePicture(enc->nv_enc, &pic);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncEncodePicture failed: %d\n", (int)st);
        goto done;
    }
    enc->first_frame = false;

    /* Lock and emit Annex-B bitstream */
    NV_ENC_LOCK_BITSTREAM lock;
    memset(&lock, 0, sizeof(lock));
    lock.version         = NV_ENC_LOCK_BITSTREAM_VER;
    lock.outputBitstream = enc->bitstream_buf;

    st = enc->libs.fn.nvEncLockBitstream(enc->nv_enc, &lock);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncLockBitstream failed: %d\n", (int)st);
        goto done;
    }
    bs_locked = true;

    double encode_ms = mono_ms() - t0;

    if (lock.bitstreamBufferPtr && lock.bitstreamSizeInBytes > 0) {
        tr_encoded_pkt_t pkt;
        pkt.data        = (const uint8_t *)lock.bitstreamBufferPtr;
        pkt.size        = (size_t)lock.bitstreamSizeInBytes;
        pkt.pts_us      = frame->pts_us;
        pkt.is_keyframe = (lock.pictureType == NV_ENC_PIC_TYPE_IDR ||
                           lock.pictureType == NV_ENC_PIC_TYPE_I);
        pkt.encode_ms   = encode_ms;
        enc->on_pkt(&pkt, enc->userdata);
    }

    rc = 0;

done:
    if (bs_locked) {
        enc->libs.fn.nvEncUnlockBitstream(enc->nv_enc, enc->bitstream_buf);
    }
    if (mapped_input) {
        enc->libs.fn.nvEncUnmapInputResource(enc->nv_enc, mapped_input);
    }
    CUcontext popped = NULL;
    enc->libs.cuCtxPopCurrent(&popped);
    pthread_mutex_unlock(&enc->lock);
    return rc;
}

int tr_nvenc_set_bitrate(void *ctx_ptr, uint32_t bitrate_bps) {
    tr_nvenc_ctx_t *enc = (tr_nvenc_ctx_t *)ctx_ptr;
    if (!enc || bitrate_bps == 0) {
        return -1;
    }

    pthread_mutex_lock(&enc->lock);
    if (bitrate_bps == enc->bitrate_bps) {
        pthread_mutex_unlock(&enc->lock);
        return 0;
    }

    if (enc->libs.cuCtxPushCurrent(enc->cu_ctx) != CUDA_SUCCESS) {
        pthread_mutex_unlock(&enc->lock);
        return -1;
    }

    uint32_t vbv = compute_vbv_bits(bitrate_bps);
    enc->enc_cfg.rcParams.averageBitRate  = bitrate_bps;
    enc->enc_cfg.rcParams.maxBitRate      = bitrate_bps;
    enc->enc_cfg.rcParams.vbvBufferSize   = vbv;
    enc->enc_cfg.rcParams.vbvInitialDelay = vbv;

    NV_ENC_RECONFIGURE_PARAMS reconf;
    memset(&reconf, 0, sizeof(reconf));
    reconf.version                       = NV_ENC_RECONFIGURE_PARAMS_VER;
    reconf.reInitEncodeParams            = enc->init_params;
    reconf.reInitEncodeParams.encodeConfig = &enc->enc_cfg;
    reconf.resetEncoder                  = 0;
    reconf.forceIDR                      = 0;

    NVENCSTATUS st = enc->libs.fn.nvEncReconfigureEncoder(enc->nv_enc, &reconf);
    if (st == NV_ENC_SUCCESS) {
        enc->bitrate_bps = bitrate_bps;
    } else {
        fprintf(stderr, "[nvenc] nvEncReconfigureEncoder(%u bps) failed: %d\n",
                bitrate_bps, (int)st);
    }

    CUcontext popped = NULL;
    enc->libs.cuCtxPopCurrent(&popped);
    pthread_mutex_unlock(&enc->lock);
    return st == NV_ENC_SUCCESS ? 0 : -1;
}

const char *tr_nvenc_backend_name(const void *ctx_ptr) {
    const tr_nvenc_ctx_t *enc = (const tr_nvenc_ctx_t *)ctx_ptr;
    return enc ? enc->backend_tag : "nvenc";
}
