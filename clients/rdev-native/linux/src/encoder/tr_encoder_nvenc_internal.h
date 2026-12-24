#pragma once

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_encoder.h"
#include "tr_nvenc_abi.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    void *cuda_so;
    void *nvenc_so;

    PFN_cuInit             cuInit;
    PFN_cuDeviceGetCount   cuDeviceGetCount;
    PFN_cuDeviceGet        cuDeviceGet;
    PFN_cuCtxCreate_v2     cuCtxCreate;
    PFN_cuCtxDestroy_v2    cuCtxDestroy;
    PFN_cuCtxPushCurrent_v2 cuCtxPushCurrent;
    PFN_cuCtxPopCurrent_v2 cuCtxPopCurrent;
    PFN_cuMemAllocPitch_v2 cuMemAllocPitch;
    PFN_cuMemFree_v2       cuMemFree;
    PFN_cuMemcpy2DAsync_v2 cuMemcpy2DAsync;
    PFN_cuMemcpy2D_v2      cuMemcpy2D;

    PFN_NvEncodeAPIGetMaxSupportedVersion getMaxSupportedVersion;
    PFN_NvEncodeAPICreateInstance         createInstance;
    NV_ENCODE_API_FUNCTION_LIST           fn;
} nvenc_libs_t;

typedef struct tr_nvenc_ctx {
    pthread_mutex_t lock;
    nvenc_libs_t    libs;
    CUcontext       cu_ctx;
    void           *nv_enc;

    tr_codec_t      codec;
    uint32_t        width;
    uint32_t        height;
    uint32_t        fps;
    uint32_t        bitrate_bps;
    char            backend_tag[24];

    NV_ENC_CONFIG            enc_cfg;
    NV_ENC_INITIALIZE_PARAMS init_params;

    CUdeviceptr           cu_buf;
    size_t                cu_pitch;
    NV_ENC_BUFFER_FORMAT  buf_fmt;
    NV_ENC_REGISTERED_PTR reg_res;
    NV_ENC_OUTPUT_PTR     bitstream_buf;
    uint8_t              *scale_buf;
    size_t                scale_buf_size;

    uint32_t     frame_idx;
    bool         first_frame;
    tr_packet_cb on_pkt;
    void        *userdata;
} tr_nvenc_ctx_t;


bool tr_nvenc_load_libs(nvenc_libs_t *l);
void tr_nvenc_unload_libs(nvenc_libs_t *l);
bool tr_nvenc_codec_guid_supported(const nvenc_libs_t *l, void *nv_enc, const NV_ENC_GUID *target);
