#include "tr_encoder_nvenc_internal.h"

static bool guid_eq(const NV_ENC_GUID *a, const NV_ENC_GUID *b) {
    return memcmp(a, b, sizeof(NV_ENC_GUID)) == 0;
}

void tr_nvenc_unload_libs(nvenc_libs_t *l) {
    if (l->nvenc_so) {
        dlclose(l->nvenc_so);
        l->nvenc_so = NULL;
    }
    if (l->cuda_so) {
        dlclose(l->cuda_so);
        l->cuda_so = NULL;
    }
}

bool tr_nvenc_load_libs(nvenc_libs_t *l) {
    memset(l, 0, sizeof(*l));

    l->cuda_so = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!l->cuda_so) {
        return false;
    }

    l->nvenc_so = dlopen("libnvidia-encode.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!l->nvenc_so) {
        tr_nvenc_unload_libs(l);
        return false;
    }

    /* Resolve CUDA Driver API symbols */
    l->cuInit           = (PFN_cuInit)dlsym(l->cuda_so, "cuInit");
    l->cuDeviceGetCount = (PFN_cuDeviceGetCount)dlsym(l->cuda_so, "cuDeviceGetCount");
    l->cuDeviceGet      = (PFN_cuDeviceGet)dlsym(l->cuda_so, "cuDeviceGet");
    l->cuCtxCreate      = (PFN_cuCtxCreate_v2)dlsym(l->cuda_so, "cuCtxCreate_v2");
    l->cuCtxDestroy     = (PFN_cuCtxDestroy_v2)dlsym(l->cuda_so, "cuCtxDestroy_v2");
    l->cuCtxPushCurrent = (PFN_cuCtxPushCurrent_v2)dlsym(l->cuda_so, "cuCtxPushCurrent_v2");
    l->cuCtxPopCurrent  = (PFN_cuCtxPopCurrent_v2)dlsym(l->cuda_so, "cuCtxPopCurrent_v2");
    l->cuMemAllocPitch  = (PFN_cuMemAllocPitch_v2)dlsym(l->cuda_so, "cuMemAllocPitch_v2");
    l->cuMemFree        = (PFN_cuMemFree_v2)dlsym(l->cuda_so, "cuMemFree_v2");
    l->cuMemcpy2DAsync  = (PFN_cuMemcpy2DAsync_v2)dlsym(l->cuda_so, "cuMemcpy2DAsync_v2");
    l->cuMemcpy2D       = (PFN_cuMemcpy2D_v2)dlsym(l->cuda_so, "cuMemcpy2D_v2");

    if (!l->cuInit || !l->cuDeviceGetCount || !l->cuDeviceGet ||
        !l->cuCtxCreate || !l->cuCtxDestroy || !l->cuCtxPushCurrent ||
        !l->cuCtxPopCurrent || !l->cuMemAllocPitch || !l->cuMemFree ||
        (!l->cuMemcpy2DAsync && !l->cuMemcpy2D)) {
        tr_nvenc_unload_libs(l);
        return false;
    }

    /* Resolve NVENC entrypoints */
    l->getMaxSupportedVersion = (PFN_NvEncodeAPIGetMaxSupportedVersion)
        dlsym(l->nvenc_so, "NvEncodeAPIGetMaxSupportedVersion");
    l->createInstance = (PFN_NvEncodeAPICreateInstance)
        dlsym(l->nvenc_so, "NvEncodeAPICreateInstance");

    if (!l->getMaxSupportedVersion || !l->createInstance) {
        tr_nvenc_unload_libs(l);
        return false;
    }

    uint32_t max_ver = 0;
    if (l->getMaxSupportedVersion(&max_ver) != NV_ENC_SUCCESS) {
        tr_nvenc_unload_libs(l);
        return false;
    }
    uint32_t max_major = max_ver >> 4;
    if (max_major < NVENCAPI_MAJOR_VERSION) {
        fprintf(stderr, "[nvenc] driver NVENC API %u.%u < required %u.%u\n",
                max_major, max_ver & 0xFU, NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION);
        tr_nvenc_unload_libs(l);
        return false;
    }

    memset(&l->fn, 0, sizeof(l->fn));
    l->fn.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    if (l->createInstance(&l->fn) != NV_ENC_SUCCESS) {
        tr_nvenc_unload_libs(l);
        return false;
    }

    if (!l->fn.nvEncOpenEncodeSessionEx || !l->fn.nvEncGetEncodeGUIDCount ||
        !l->fn.nvEncGetEncodeGUIDs || !l->fn.nvEncGetEncodePresetConfigEx ||
        !l->fn.nvEncInitializeEncoder || !l->fn.nvEncCreateBitstreamBuffer ||
        !l->fn.nvEncDestroyBitstreamBuffer || !l->fn.nvEncRegisterResource ||
        !l->fn.nvEncUnregisterResource || !l->fn.nvEncMapInputResource ||
        !l->fn.nvEncUnmapInputResource || !l->fn.nvEncEncodePicture ||
        !l->fn.nvEncLockBitstream || !l->fn.nvEncUnlockBitstream ||
        !l->fn.nvEncReconfigureEncoder || !l->fn.nvEncDestroyEncoder) {
        tr_nvenc_unload_libs(l);
        return false;
    }

    return true;
}

bool tr_nvenc_codec_guid_supported(const nvenc_libs_t *l, void *nv_enc, const NV_ENC_GUID *target) {
    uint32_t count = 0;
    if (l->fn.nvEncGetEncodeGUIDCount(nv_enc, &count) != NV_ENC_SUCCESS || count == 0) {
        return false;
    }
    if (count > 32) {
        count = 32;
    }
    NV_ENC_GUID guids[32];
    uint32_t actual = 0;
    if (l->fn.nvEncGetEncodeGUIDs(nv_enc, guids, count, &actual) != NV_ENC_SUCCESS) {
        return false;
    }
    for (uint32_t i = 0; i < actual; i++) {
        if (guid_eq(&guids[i], target)) {
            return true;
        }
    }
    return false;
}

bool tr_nvenc_supports_hevc(void) {
    static pthread_mutex_t probe_lock = PTHREAD_MUTEX_INITIALIZER;
    static int cached = -1;

    pthread_mutex_lock(&probe_lock);
    if (cached >= 0) {
        bool res = (cached == 1);
        pthread_mutex_unlock(&probe_lock);
        return res;
    }

    bool supported = false;
    nvenc_libs_t libs;
    if (tr_nvenc_load_libs(&libs)) {
        int dev_count = 0;
        CUdevice dev = 0;
        CUcontext cu_ctx = NULL;
        void *nv_enc = NULL;

        if (libs.cuInit(0) == CUDA_SUCCESS &&
            libs.cuDeviceGetCount(&dev_count) == CUDA_SUCCESS && dev_count > 0 &&
            libs.cuDeviceGet(&dev, 0) == CUDA_SUCCESS &&
            libs.cuCtxCreate(&cu_ctx, 0, dev) == CUDA_SUCCESS) {
            NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS sess;
            memset(&sess, 0, sizeof(sess));
            sess.version    = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
            sess.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
            sess.device     = cu_ctx;
            sess.apiVersion = NVENCAPI_VERSION;

            if (libs.fn.nvEncOpenEncodeSessionEx(&sess, &nv_enc) == NV_ENC_SUCCESS && nv_enc) {
                supported = tr_nvenc_codec_guid_supported(&libs, nv_enc, &NV_ENC_CODEC_HEVC_GUID);
                libs.fn.nvEncDestroyEncoder(nv_enc);
            }
            CUcontext popped = NULL;
            libs.cuCtxPopCurrent(&popped);
            libs.cuCtxDestroy(cu_ctx);
        }
        tr_nvenc_unload_libs(&libs);
    }

    cached = supported ? 1 : 0;
    pthread_mutex_unlock(&probe_lock);
    return supported;
}

bool tr_nvenc_probe(bool *has_h264, bool *has_hevc) {
    if (has_h264) *has_h264 = false;
    if (has_hevc) *has_hevc = false;

    bool h264 = false, hevc = false;
    nvenc_libs_t libs;
    if (tr_nvenc_load_libs(&libs)) {
        int dev_count = 0;
        CUdevice dev = 0;
        CUcontext cu_ctx = NULL;
        void *nv_enc = NULL;

        if (libs.cuInit(0) == CUDA_SUCCESS &&
            libs.cuDeviceGetCount(&dev_count) == CUDA_SUCCESS && dev_count > 0 &&
            libs.cuDeviceGet(&dev, 0) == CUDA_SUCCESS &&
            libs.cuCtxCreate(&cu_ctx, 0, dev) == CUDA_SUCCESS) {
            NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS sess;
            memset(&sess, 0, sizeof(sess));
            sess.version    = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
            sess.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
            sess.device     = cu_ctx;
            sess.apiVersion = NVENCAPI_VERSION;

            if (libs.fn.nvEncOpenEncodeSessionEx(&sess, &nv_enc) == NV_ENC_SUCCESS && nv_enc) {
                h264 = tr_nvenc_codec_guid_supported(&libs, nv_enc, &NV_ENC_CODEC_H264_GUID);
                hevc = tr_nvenc_codec_guid_supported(&libs, nv_enc, &NV_ENC_CODEC_HEVC_GUID);
                libs.fn.nvEncDestroyEncoder(nv_enc);
            }
            CUcontext popped = NULL;
            libs.cuCtxPopCurrent(&popped);
            libs.cuCtxDestroy(cu_ctx);
        }
        tr_nvenc_unload_libs(&libs);
    }

    if (has_h264) *has_h264 = h264;
    if (has_hevc) *has_hevc = hevc;
    return h264 || hevc;
}
