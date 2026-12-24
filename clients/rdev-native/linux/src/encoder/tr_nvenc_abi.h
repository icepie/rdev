#pragma once

/*
 * Minimal pure-C11 NVIDIA Video Codec SDK 12.0+ & CUDA Driver API ABI definitions
 * for runtime dlopen("libcuda.so.1") and dlopen("libnvidia-encode.so.1").
 *
 * Zero external NVIDIA headers or SDK packages required at build time.
 * Struct layouts and version macros match NVIDIA Video Codec SDK 12.0 (LP64 Linux),
 * which is backwards-compatible with all R520..R620+ drivers (NVENC API 12.x & 13.x).
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Minimal CUDA Driver API (libcuda.so.1)
 * ========================================================================= */

typedef int CUresult;
typedef int CUdevice;
typedef struct CUctx_st *CUcontext;
typedef struct CUstream_st *CUstream;
typedef uint64_t CUdeviceptr;

#define CUDA_SUCCESS 0

typedef enum {
    CU_MEMORYTYPE_HOST    = 0x01,
    CU_MEMORYTYPE_DEVICE  = 0x02,
    CU_MEMORYTYPE_ARRAY   = 0x03,
    CU_MEMORYTYPE_UNIFIED = 0x04
} CUmemorytype;

typedef struct CUDA_MEMCPY2D_st {
    size_t       srcXInBytes;
    size_t       srcY;
    CUmemorytype srcMemoryType;
    const void  *srcHost;
    CUdeviceptr  srcDevice;
    void        *srcArray;
    size_t       srcPitch;

    size_t       dstXInBytes;
    size_t       dstY;
    CUmemorytype dstMemoryType;
    void        *dstHost;
    CUdeviceptr  dstDevice;
    void        *dstArray;
    size_t       dstPitch;

    size_t       WidthInBytes;
    size_t       Height;
} CUDA_MEMCPY2D;

typedef CUresult (*PFN_cuInit)(unsigned int Flags);
typedef CUresult (*PFN_cuDeviceGetCount)(int *count);
typedef CUresult (*PFN_cuDeviceGet)(CUdevice *device, int ordinal);
typedef CUresult (*PFN_cuCtxCreate_v2)(CUcontext *pctx, unsigned int flags, CUdevice dev);
typedef CUresult (*PFN_cuCtxDestroy_v2)(CUcontext ctx);
typedef CUresult (*PFN_cuCtxPushCurrent_v2)(CUcontext ctx);
typedef CUresult (*PFN_cuCtxPopCurrent_v2)(CUcontext *pctx);
typedef CUresult (*PFN_cuMemAllocPitch_v2)(CUdeviceptr *dptr, size_t *pPitch,
                                           size_t WidthInBytes, size_t Height,
                                           unsigned int ElementSizeBytes);
typedef CUresult (*PFN_cuMemFree_v2)(CUdeviceptr dptr);
typedef CUresult (*PFN_cuMemcpy2DAsync_v2)(const CUDA_MEMCPY2D *pCopy, CUstream hStream);
typedef CUresult (*PFN_cuMemcpy2D_v2)(const CUDA_MEMCPY2D *pCopy);

/* =========================================================================
 * Minimal NVENC API 12.0 ABI (libnvidia-encode.so.1)
 * ========================================================================= */

#define NVENCAPI_MAJOR_VERSION 12U
#define NVENCAPI_MINOR_VERSION 0U
#define NVENCAPI_VERSION (NVENCAPI_MAJOR_VERSION | (NVENCAPI_MINOR_VERSION << 24))
#define NVENCAPI_STRUCT_VERSION(ver) ((uint32_t)NVENCAPI_VERSION | ((uint32_t)(ver) << 16) | (0x7U << 28))

#define NVENC_INFINITE_GOPLENGTH 0xffffffffU
#define NV_ENC_LEVEL_AUTOSELECT  0U

typedef struct _NV_ENC_GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} NV_ENC_GUID;

typedef void *NV_ENC_INPUT_PTR;
typedef void *NV_ENC_OUTPUT_PTR;
typedef void *NV_ENC_REGISTERED_PTR;

typedef enum _NVENCSTATUS {
    NV_ENC_SUCCESS                           = 0,
    NV_ENC_ERR_NO_ENCODE_DEVICE              = 1,
    NV_ENC_ERR_UNSUPPORTED_DEVICE            = 2,
    NV_ENC_ERR_INVALID_ENCODERDEVICE         = 3,
    NV_ENC_ERR_INVALID_DEVICE                = 4,
    NV_ENC_ERR_DEVICE_NOT_EXIST              = 5,
    NV_ENC_ERR_INVALID_PTR                   = 6,
    NV_ENC_ERR_INVALID_EVENT                 = 7,
    NV_ENC_ERR_INVALID_PARAM                 = 8,
    NV_ENC_ERR_INVALID_CALL                  = 9,
    NV_ENC_ERR_OUT_OF_MEMORY                 = 10,
    NV_ENC_ERR_ENCODER_NOT_INITIALIZED       = 11,
    NV_ENC_ERR_UNSUPPORTED_PARAM             = 12,
    NV_ENC_ERR_LOCK_BUSY                     = 13,
    NV_ENC_ERR_NOT_ENOUGH_BUFFER             = 14,
    NV_ENC_ERR_INVALID_VERSION               = 15,
    NV_ENC_ERR_MAP_FAILED                    = 16,
    NV_ENC_ERR_NEED_MORE_INPUT               = 17,
    NV_ENC_ERR_ENCODER_BUSY                  = 18,
    NV_ENC_ERR_EVENT_NOT_REGISTERD           = 19,
    NV_ENC_ERR_GENERIC                       = 20,
    NV_ENC_ERR_INCOMPATIBLE_CLIENT_KEY       = 21,
    NV_ENC_ERR_UNIMPLEMENTED                 = 22,
    NV_ENC_ERR_RESOURCE_REGISTER_FAILED      = 23,
    NV_ENC_ERR_RESOURCE_NOT_REGISTERED       = 24,
    NV_ENC_ERR_RESOURCE_NOT_MAPPED           = 25
} NVENCSTATUS;

/* Codec GUIDs */
static const NV_ENC_GUID NV_ENC_CODEC_H264_GUID = {
    0x6bc82762, 0x4e63, 0x4ca4, { 0xaa, 0x85, 0x1e, 0x50, 0xf3, 0x21, 0xf6, 0xbf }
};
static const NV_ENC_GUID NV_ENC_CODEC_HEVC_GUID = {
    0x790cdc88, 0x4522, 0x4d7b, { 0x94, 0x25, 0xbd, 0xa9, 0x97, 0x5f, 0x76, 0x03 }
};

/* Profile GUIDs */
static const NV_ENC_GUID NV_ENC_H264_PROFILE_BASELINE_GUID = {
    0x0727bcaa, 0x78c4, 0x4c83, { 0x8c, 0x2f, 0xef, 0x3d, 0xff, 0x26, 0x7c, 0x6a }
};
static const NV_ENC_GUID NV_ENC_H264_PROFILE_MAIN_GUID = {
    0x60b5c1d4, 0x67fe, 0x4790, { 0x94, 0xd5, 0xc4, 0x72, 0x6d, 0x7b, 0x6e, 0x6d }
};
static const NV_ENC_GUID NV_ENC_H264_PROFILE_HIGH_GUID = {
    0xe7cbc309, 0x4f7a, 0x4b89, { 0xaf, 0x2a, 0xd5, 0x37, 0xc9, 0x2b, 0xe3, 0x10 }
};
static const NV_ENC_GUID NV_ENC_H264_PROFILE_CONSTRAINED_HIGH_GUID = {
    0xaec1bd87, 0xe85b, 0x48f2, { 0x84, 0xc3, 0x98, 0xbc, 0xa6, 0x28, 0x50, 0x72 }
};
static const NV_ENC_GUID NV_ENC_HEVC_PROFILE_MAIN_GUID = {
    0xb514c39a, 0xb55b, 0x40fa, { 0x87, 0x8f, 0xf1, 0x25, 0x3b, 0x4d, 0xfd, 0xec }
};

/* Preset GUIDs */
static const NV_ENC_GUID NV_ENC_PRESET_P1_GUID = {
    0xfc0a8d3e, 0x45f8, 0x4cf8, { 0x80, 0xc7, 0x29, 0x88, 0x71, 0x59, 0x0e, 0xbf }
};
static const NV_ENC_GUID NV_ENC_PRESET_P2_GUID = {
    0xf581cfb8, 0x88d6, 0x4381, { 0x93, 0xf0, 0xdf, 0x13, 0xf9, 0xc2, 0x7d, 0xab }
};

typedef enum _NV_ENC_BUFFER_FORMAT {
    NV_ENC_BUFFER_FORMAT_UNDEFINED      = 0x00000000,
    NV_ENC_BUFFER_FORMAT_NV12           = 0x00000001,
    NV_ENC_BUFFER_FORMAT_YV12           = 0x00000010,
    NV_ENC_BUFFER_FORMAT_IYUV           = 0x00000100,
    NV_ENC_BUFFER_FORMAT_YUV444         = 0x00001000,
    NV_ENC_BUFFER_FORMAT_YUV420_10BIT   = 0x00010000,
    NV_ENC_BUFFER_FORMAT_YUV444_10BIT   = 0x00100000,
    NV_ENC_BUFFER_FORMAT_ARGB           = 0x01000000,
    NV_ENC_BUFFER_FORMAT_ARGB10         = 0x02000000,
    NV_ENC_BUFFER_FORMAT_AYUV           = 0x04000000,
    NV_ENC_BUFFER_FORMAT_ABGR           = 0x10000000,
    NV_ENC_BUFFER_FORMAT_ABGR10         = 0x20000000,
    NV_ENC_BUFFER_FORMAT_U8             = 0x40000000
} NV_ENC_BUFFER_FORMAT;

typedef enum _NV_ENC_PARAMS_RC_MODE {
    NV_ENC_PARAMS_RC_CONSTQP = 0x0,
    NV_ENC_PARAMS_RC_VBR     = 0x1,
    NV_ENC_PARAMS_RC_CBR     = 0x2
} NV_ENC_PARAMS_RC_MODE;

typedef enum _NV_ENC_PIC_FLAGS {
    NV_ENC_PIC_FLAG_FORCEINTRA    = 0x1,
    NV_ENC_PIC_FLAG_FORCEIDR      = 0x2,
    NV_ENC_PIC_FLAG_OUTPUT_SPSPPS = 0x4,
    NV_ENC_PIC_FLAG_EOS           = 0x8
} NV_ENC_PIC_FLAGS;

typedef enum _NV_ENC_PIC_STRUCT {
    NV_ENC_PIC_STRUCT_FRAME            = 0x01,
    NV_ENC_PIC_STRUCT_FIELD_TOP_BOTTOM = 0x02,
    NV_ENC_PIC_STRUCT_FIELD_BOTTOM_TOP = 0x03
} NV_ENC_PIC_STRUCT;

typedef enum _NV_ENC_PIC_TYPE {
    NV_ENC_PIC_TYPE_P             = 0x0,
    NV_ENC_PIC_TYPE_B             = 0x01,
    NV_ENC_PIC_TYPE_I             = 0x02,
    NV_ENC_PIC_TYPE_IDR           = 0x03,
    NV_ENC_PIC_TYPE_BI            = 0x04,
    NV_ENC_PIC_TYPE_SKIPPED       = 0x05,
    NV_ENC_PIC_TYPE_INTRA_REFRESH = 0x06,
    NV_ENC_PIC_TYPE_NONREF_P      = 0x07,
    NV_ENC_PIC_TYPE_UNKNOWN       = 0xFF
} NV_ENC_PIC_TYPE;

typedef enum _NV_ENC_DEVICE_TYPE {
    NV_ENC_DEVICE_TYPE_DIRECTX = 0x0,
    NV_ENC_DEVICE_TYPE_CUDA    = 0x1,
    NV_ENC_DEVICE_TYPE_OPENGL  = 0x2
} NV_ENC_DEVICE_TYPE;

typedef enum _NV_ENC_INPUT_RESOURCE_TYPE {
    NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX       = 0x0,
    NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR = 0x1,
    NV_ENC_INPUT_RESOURCE_TYPE_CUDAARRAY     = 0x2,
    NV_ENC_INPUT_RESOURCE_TYPE_OPENGL_TEX    = 0x3
} NV_ENC_INPUT_RESOURCE_TYPE;

typedef enum _NV_ENC_BUFFER_USAGE {
    NV_ENC_INPUT_IMAGE          = 0x0,
    NV_ENC_OUTPUT_MOTION_VECTOR = 0x1,
    NV_ENC_OUTPUT_BITSTREAM     = 0x2
} NV_ENC_BUFFER_USAGE;

typedef enum _NV_ENC_PARAMS_FRAME_FIELD_MODE {
    NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME = 0x01,
    NV_ENC_PARAMS_FRAME_FIELD_MODE_FIELD = 0x02,
    NV_ENC_PARAMS_FRAME_FIELD_MODE_MBAFF = 0x03
} NV_ENC_PARAMS_FRAME_FIELD_MODE;

typedef enum _NV_ENC_TUNING_INFO {
    NV_ENC_TUNING_INFO_UNDEFINED         = 0,
    NV_ENC_TUNING_INFO_HIGH_QUALITY      = 1,
    NV_ENC_TUNING_INFO_LOW_LATENCY       = 2,
    NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY = 3,
    NV_ENC_TUNING_INFO_LOSSLESS          = 4
} NV_ENC_TUNING_INFO;

typedef enum _NV_ENC_MULTI_PASS {
    NV_ENC_MULTI_PASS_DISABLED               = 0x0,
    NV_ENC_TWO_PASS_QUARTER_RESOLUTION       = 0x1,
    NV_ENC_TWO_PASS_FULL_RESOLUTION          = 0x2
} NV_ENC_MULTI_PASS;

typedef enum _NV_ENC_H264_ENTROPY_CODING_MODE {
    NV_ENC_H264_ENTROPY_CODING_MODE_AUTOSELECT = 0x0,
    NV_ENC_H264_ENTROPY_CODING_MODE_CABAC      = 0x1,
    NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC      = 0x2
} NV_ENC_H264_ENTROPY_CODING_MODE;

typedef struct _NV_ENC_CAPS_PARAM {
    uint32_t version;
    uint32_t capsToQuery;
    uint32_t reserved[62];
} NV_ENC_CAPS_PARAM;
#define NV_ENC_CAPS_PARAM_VER NVENCAPI_STRUCT_VERSION(1)

typedef struct _NV_ENC_CREATE_BITSTREAM_BUFFER {
    uint32_t          version;
    uint32_t          size;
    uint32_t          memoryHeap;
    uint32_t          reserved;
    NV_ENC_OUTPUT_PTR bitstreamBuffer;
    void             *bitstreamBufferPtr;
    uint32_t          reserved1[58];
    void             *reserved2[64];
} NV_ENC_CREATE_BITSTREAM_BUFFER;
#define NV_ENC_CREATE_BITSTREAM_BUFFER_VER NVENCAPI_STRUCT_VERSION(1)

typedef struct _NV_ENC_QP {
    uint32_t qpInterP;
    uint32_t qpInterB;
    uint32_t qpIntra;
} NV_ENC_QP;

typedef struct _NV_ENC_RC_PARAMS {
    uint32_t              version;
    NV_ENC_PARAMS_RC_MODE rateControlMode;
    NV_ENC_QP             constQP;
    uint32_t              averageBitRate;
    uint32_t              maxBitRate;
    uint32_t              vbvBufferSize;
    uint32_t              vbvInitialDelay;
    uint32_t              enableMinQP       : 1;
    uint32_t              enableMaxQP       : 1;
    uint32_t              enableInitialRCQP : 1;
    uint32_t              enableAQ          : 1;
    uint32_t              reservedBitField1 : 1;
    uint32_t              enableLookahead   : 1;
    uint32_t              disableIadapt     : 1;
    uint32_t              disableBadapt     : 1;
    uint32_t              enableTemporalAQ  : 1;
    uint32_t              zeroReorderDelay  : 1;
    uint32_t              enableNonRefP     : 1;
    uint32_t              strictGOPTarget   : 1;
    uint32_t              aqStrength        : 4;
    uint32_t              reservedBitFields : 16;
    NV_ENC_QP             minQP;
    NV_ENC_QP             maxQP;
    NV_ENC_QP             initialRCQP;
    uint32_t              temporallayerIdxMask;
    uint8_t               temporalLayerQP[8];
    uint8_t               targetQuality;
    uint8_t               targetQualityLSB;
    uint16_t              lookaheadDepth;
    uint8_t               lowDelayKeyFrameScale;
    int8_t                yDcQPIndexOffset;
    int8_t                uDcQPIndexOffset;
    int8_t                vDcQPIndexOffset;
    uint32_t              qpMapMode;
    NV_ENC_MULTI_PASS     multiPass;
    uint32_t              alphaLayerBitrateRatio;
    int8_t                cbQPIndexOffset;
    int8_t                crQPIndexOffset;
    uint16_t              reserved2;
    uint32_t              reserved[4];
} NV_ENC_RC_PARAMS;
#define NV_ENC_RC_PARAMS_VER NVENCAPI_STRUCT_VERSION(1)

typedef struct _NV_ENC_CONFIG_VUI_PARAMETERS {
    uint32_t overscanInfoPresentFlag;
    uint32_t overscanInfo;
    uint32_t videoSignalTypePresentFlag;
    uint32_t videoFormat;
    uint32_t videoFullRangeFlag;
    uint32_t colourDescriptionPresentFlag;
    uint32_t colourPrimaries;
    uint32_t transferCharacteristics;
    uint32_t colourMatrix;
    uint32_t chromaSampleLocationFlag;
    uint32_t chromaSampleLocationTop;
    uint32_t chromaSampleLocationBot;
    uint32_t bitstreamRestrictionFlag;
    uint32_t timingInfoPresentFlag;
    uint32_t numUnitInTicks;
    uint32_t timeScale;
    uint32_t reserved[12];
} NV_ENC_CONFIG_VUI_PARAMETERS;

typedef struct _NVENC_EXTERNAL_ME_HINT_COUNTS_PER_BLOCKTYPE {
    uint32_t numCandsPerBlk16x16 : 4;
    uint32_t numCandsPerBlk16x8  : 4;
    uint32_t numCandsPerBlk8x16  : 4;
    uint32_t numCandsPerBlk8x8   : 4;
    uint32_t numCandsPerSb       : 8;
    uint32_t reserved            : 8;
    uint32_t reserved1[3];
} NVENC_EXTERNAL_ME_HINT_COUNTS_PER_BLOCKTYPE;

typedef struct _NV_ENC_CONFIG_H264 {
    uint32_t enableTemporalSVC               : 1;
    uint32_t enableStereoMVC                 : 1;
    uint32_t hierarchicalPFrames             : 1;
    uint32_t hierarchicalBFrames             : 1;
    uint32_t outputBufferingPeriodSEI        : 1;
    uint32_t outputPictureTimingSEI          : 1;
    uint32_t outputAUD                       : 1;
    uint32_t disableSPSPPS                   : 1;
    uint32_t outputFramePackingSEI           : 1;
    uint32_t outputRecoveryPointSEI          : 1;
    uint32_t enableIntraRefresh              : 1;
    uint32_t enableConstrainedEncoding       : 1;
    uint32_t repeatSPSPPS                    : 1;
    uint32_t enableVFR                       : 1;
    uint32_t enableLTR                       : 1;
    uint32_t qpPrimeYZeroTransformBypassFlag : 1;
    uint32_t useConstrainedIntraPred         : 1;
    uint32_t enableFillerDataInsertion       : 1;
    uint32_t disableSVCPrefixNalu            : 1;
    uint32_t enableScalabilityInfoSEI        : 1;
    uint32_t singleSliceIntraRefresh         : 1;
    uint32_t enableTimeCode                  : 1;
    uint32_t reservedBitFields               : 10;
    uint32_t level;
    uint32_t idrPeriod;
    uint32_t separateColourPlaneFlag;
    uint32_t disableDeblockingFilterIDC;
    uint32_t numTemporalLayers;
    uint32_t spsId;
    uint32_t ppsId;
    uint32_t adaptiveTransformMode;
    uint32_t fmoMode;
    uint32_t bdirectMode;
    NV_ENC_H264_ENTROPY_CODING_MODE entropyCodingMode;
    uint32_t stereoMode;
    uint32_t intraRefreshPeriod;
    uint32_t intraRefreshCnt;
    uint32_t maxNumRefFrames;
    uint32_t sliceMode;
    uint32_t sliceModeData;
    NV_ENC_CONFIG_VUI_PARAMETERS h264VUIParameters;
    uint32_t ltrNumFrames;
    uint32_t ltrTrustMode;
    uint32_t chromaFormatIDC;
    uint32_t maxTemporalLayers;
    uint32_t useBFramesAsRef;
    uint32_t numRefL0;
    uint32_t numRefL1;
    uint32_t reserved1[267];
    void    *reserved2[64];
} NV_ENC_CONFIG_H264;

typedef struct _NV_ENC_CONFIG_HEVC {
    uint32_t level;
    uint32_t tier;
    uint32_t minCUSize;
    uint32_t maxCUSize;
    uint32_t useConstrainedIntraPred           : 1;
    uint32_t disableDeblockAcrossSliceBoundary : 1;
    uint32_t outputBufferingPeriodSEI          : 1;
    uint32_t outputPictureTimingSEI            : 1;
    uint32_t outputAUD                         : 1;
    uint32_t enableLTR                         : 1;
    uint32_t disableSPSPPS                     : 1;
    uint32_t repeatSPSPPS                      : 1;
    uint32_t enableIntraRefresh                : 1;
    uint32_t chromaFormatIDC                   : 2;
    uint32_t pixelBitDepthMinus8               : 3;
    uint32_t enableFillerDataInsertion         : 1;
    uint32_t enableConstrainedEncoding         : 1;
    uint32_t enableAlphaLayerEncoding          : 1;
    uint32_t singleSliceIntraRefresh           : 1;
    uint32_t outputRecoveryPointSEI            : 1;
    uint32_t outputTimeCodeSEI                 : 1;
    uint32_t reserved                          : 12;
    uint32_t idrPeriod;
    uint32_t intraRefreshPeriod;
    uint32_t intraRefreshCnt;
    uint32_t maxNumRefFramesInDPB;
    uint32_t ltrNumFrames;
    uint32_t vpsId;
    uint32_t spsId;
    uint32_t ppsId;
    uint32_t sliceMode;
    uint32_t sliceModeData;
    uint32_t maxTemporalLayersMinus1;
    NV_ENC_CONFIG_VUI_PARAMETERS hevcVUIParameters;
    uint32_t ltrTrustMode;
    uint32_t useBFramesAsRef;
    uint32_t numRefL0;
    uint32_t numRefL1;
    uint32_t reserved1[214];
    void    *reserved2[64];
} NV_ENC_CONFIG_HEVC;

typedef union _NV_ENC_CODEC_CONFIG {
    NV_ENC_CONFIG_H264 h264Config;
    NV_ENC_CONFIG_HEVC hevcConfig;
    uint32_t           reserved[320];
} NV_ENC_CODEC_CONFIG;

typedef struct _NV_ENC_CONFIG {
    uint32_t                       version;
    NV_ENC_GUID                    profileGUID;
    uint32_t                       gopLength;
    int32_t                        frameIntervalP;
    uint32_t                       monoChromeEncoding;
    NV_ENC_PARAMS_FRAME_FIELD_MODE frameFieldMode;
    uint32_t                       mvPrecision;
    NV_ENC_RC_PARAMS               rcParams;
    NV_ENC_CODEC_CONFIG            encodeCodecConfig;
    uint32_t                       reserved[278];
    void                          *reserved2[64];
} NV_ENC_CONFIG;
#define NV_ENC_CONFIG_VER (NVENCAPI_STRUCT_VERSION(8) | (1U << 31))

typedef struct _NV_ENC_INITIALIZE_PARAMS {
    uint32_t            version;
    NV_ENC_GUID         encodeGUID;
    NV_ENC_GUID         presetGUID;
    uint32_t            encodeWidth;
    uint32_t            encodeHeight;
    uint32_t            darWidth;
    uint32_t            darHeight;
    uint32_t            frameRateNum;
    uint32_t            frameRateDen;
    uint32_t            enableEncodeAsync;
    uint32_t            enablePTD;
    uint32_t            reportSliceOffsets       : 1;
    uint32_t            enableSubFrameWrite      : 1;
    uint32_t            enableExternalMEHints    : 1;
    uint32_t            enableMEOnlyMode         : 1;
    uint32_t            enableWeightedPrediction : 1;
    uint32_t            enableOutputInVidmem     : 1;
    uint32_t            reservedBitFields        : 26;
    uint32_t            privDataSize;
    void               *privData;
    NV_ENC_CONFIG      *encodeConfig;
    uint32_t            maxEncodeWidth;
    uint32_t            maxEncodeHeight;
    NVENC_EXTERNAL_ME_HINT_COUNTS_PER_BLOCKTYPE maxMEHintCountsPerBlock[2];
    NV_ENC_TUNING_INFO  tuningInfo;
    NV_ENC_BUFFER_FORMAT bufferFormat;
    uint32_t            reserved[287];
    void               *reserved2[64];
} NV_ENC_INITIALIZE_PARAMS;
#define NV_ENC_INITIALIZE_PARAMS_VER (NVENCAPI_STRUCT_VERSION(5) | (1U << 31))

typedef struct _NV_ENC_RECONFIGURE_PARAMS {
    uint32_t                 version;
    NV_ENC_INITIALIZE_PARAMS reInitEncodeParams;
    uint32_t                 resetEncoder : 1;
    uint32_t                 forceIDR     : 1;
    uint32_t                 reserved     : 30;
} NV_ENC_RECONFIGURE_PARAMS;
#define NV_ENC_RECONFIGURE_PARAMS_VER (NVENCAPI_STRUCT_VERSION(1) | (1U << 31))

typedef struct _NV_ENC_PRESET_CONFIG {
    uint32_t      version;
    NV_ENC_CONFIG presetCfg;
    uint32_t      reserved1[255];
    void         *reserved2[64];
} NV_ENC_PRESET_CONFIG;
#define NV_ENC_PRESET_CONFIG_VER (NVENCAPI_STRUCT_VERSION(4) | (1U << 31))

typedef struct _NV_ENC_CODEC_PIC_PARAMS_OPAQUE {
    uint64_t opaque[194]; /* exact 1552-byte size and 8-byte alignment of NV_ENC_CODEC_PIC_PARAMS */
} NV_ENC_CODEC_PIC_PARAMS_OPAQUE;

typedef struct _NV_ENC_PIC_PARAMS {
    uint32_t                       version;
    uint32_t                       inputWidth;
    uint32_t                       inputHeight;
    uint32_t                       inputPitch;
    uint32_t                       encodePicFlags;
    uint32_t                       frameIdx;
    uint64_t                       inputTimeStamp;
    uint64_t                       inputDuration;
    NV_ENC_INPUT_PTR               inputBuffer;
    NV_ENC_OUTPUT_PTR              outputBitstream;
    void                          *completionEvent;
    NV_ENC_BUFFER_FORMAT           bufferFmt;
    NV_ENC_PIC_STRUCT              pictureStruct;
    NV_ENC_PIC_TYPE                pictureType;
    NV_ENC_CODEC_PIC_PARAMS_OPAQUE codecPicParams;
    NVENC_EXTERNAL_ME_HINT_COUNTS_PER_BLOCKTYPE meHintCountsPerBlock[2];
    void                          *meExternalHints;
    uint32_t                       reserved1[6];
    void                          *reserved2[2];
    int8_t                        *qpDeltaMap;
    uint32_t                       qpDeltaMapSize;
    uint32_t                       reservedBitFields;
    uint16_t                       meHintRefPicDist[2];
    NV_ENC_INPUT_PTR               alphaBuffer;
    void                          *meExternalSbHints;
    uint32_t                       meSbHintsCount;
    uint32_t                       reserved3[285];
    void                          *reserved4[58];
} NV_ENC_PIC_PARAMS;
#define NV_ENC_PIC_PARAMS_VER (NVENCAPI_STRUCT_VERSION(6) | (1U << 31))

typedef struct _NV_ENC_LOCK_BITSTREAM {
    uint32_t          version;
    uint32_t          doNotWait         : 1;
    uint32_t          ltrFrame          : 1;
    uint32_t          getRCStats        : 1;
    uint32_t          reservedBitFields : 29;
    void             *outputBitstream;
    uint32_t         *sliceOffsets;
    uint32_t          frameIdx;
    uint32_t          hwEncodeStatus;
    uint32_t          numSlices;
    uint32_t          bitstreamSizeInBytes;
    uint64_t          outputTimeStamp;
    uint64_t          outputDuration;
    void             *bitstreamBufferPtr;
    NV_ENC_PIC_TYPE   pictureType;
    NV_ENC_PIC_STRUCT pictureStruct;
    uint32_t          frameAvgQP;
    uint32_t          frameSatd;
    uint32_t          ltrFrameIdx;
    uint32_t          ltrFrameBitmap;
    uint32_t          temporalId;
    uint32_t          reserved[12];
    uint32_t          intraMBCount;
    uint32_t          interMBCount;
    int32_t           averageMVX;
    int32_t           averageMVY;
    uint32_t          alphaLayerSizeInBytes;
    uint32_t          reserved1[218];
    void             *reserved2[64];
} NV_ENC_LOCK_BITSTREAM;
#define NV_ENC_LOCK_BITSTREAM_VER NVENCAPI_STRUCT_VERSION(2)

typedef struct _NV_ENC_MAP_INPUT_RESOURCE {
    uint32_t              version;
    uint32_t              subResourceIndex;
    void                 *inputResource;
    NV_ENC_REGISTERED_PTR registeredResource;
    NV_ENC_INPUT_PTR      mappedResource;
    NV_ENC_BUFFER_FORMAT  mappedBufferFmt;
    uint32_t              reserved1[251];
    void                 *reserved2[63];
} NV_ENC_MAP_INPUT_RESOURCE;
#define NV_ENC_MAP_INPUT_RESOURCE_VER NVENCAPI_STRUCT_VERSION(4)

typedef struct _NV_ENC_REGISTER_RESOURCE {
    uint32_t                   version;
    NV_ENC_INPUT_RESOURCE_TYPE resourceType;
    uint32_t                   width;
    uint32_t                   height;
    uint32_t                   pitch;
    uint32_t                   subResourceIndex;
    void                      *resourceToRegister;
    NV_ENC_REGISTERED_PTR      registeredResource;
    NV_ENC_BUFFER_FORMAT       bufferFormat;
    NV_ENC_BUFFER_USAGE        bufferUsage;
    void                      *pInputFencePoint;
    uint32_t                   reserved1[247];
    void                      *reserved2[61];
} NV_ENC_REGISTER_RESOURCE;
#define NV_ENC_REGISTER_RESOURCE_VER NVENCAPI_STRUCT_VERSION(4)

typedef struct _NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS {
    uint32_t           version;
    NV_ENC_DEVICE_TYPE deviceType;
    void              *device;
    void              *reserved;
    uint32_t           apiVersion;
    uint32_t           reserved1[253];
    void              *reserved2[64];
} NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS;
#define NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER NVENCAPI_STRUCT_VERSION(1)

/* NVENC Function Pointer Typedefs */
typedef NVENCSTATUS (*PNVENCOPENENCODESESSIONEX)(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS *openSessionExParams, void **encoder);
typedef NVENCSTATUS (*PNVENCGETENCODEGUIDCOUNT)(void *encoder, uint32_t *encodeGUIDCount);
typedef NVENCSTATUS (*PNVENCGETENCODEGUIDS)(void *encoder, NV_ENC_GUID *GUIDs, uint32_t guidArraySize, uint32_t *GUIDCount);
typedef NVENCSTATUS (*PNVENCGETENCODEPRESETCONFIGEX)(void *encoder, NV_ENC_GUID encodeGUID, NV_ENC_GUID presetGUID, NV_ENC_TUNING_INFO tuningInfo, NV_ENC_PRESET_CONFIG *presetConfig);
typedef NVENCSTATUS (*PNVENCINITIALIZEENCODER)(void *encoder, NV_ENC_INITIALIZE_PARAMS *createEncodeParams);
typedef NVENCSTATUS (*PNVENCCREATEBITSTREAMBUFFER)(void *encoder, NV_ENC_CREATE_BITSTREAM_BUFFER *createBitstreamBufferParams);
typedef NVENCSTATUS (*PNVENCDESTROYBITSTREAMBUFFER)(void *encoder, NV_ENC_OUTPUT_PTR bitstreamBuffer);
typedef NVENCSTATUS (*PNVENCENCODEPICTURE)(void *encoder, NV_ENC_PIC_PARAMS *encodePicParams);
typedef NVENCSTATUS (*PNVENCLOCKBITSTREAM)(void *encoder, NV_ENC_LOCK_BITSTREAM *lockBitstreamBufferParams);
typedef NVENCSTATUS (*PNVENCUNLOCKBITSTREAM)(void *encoder, NV_ENC_OUTPUT_PTR bitstreamBuffer);
typedef NVENCSTATUS (*PNVENCMAPINPUTRESOURCE)(void *encoder, NV_ENC_MAP_INPUT_RESOURCE *mapInputResParams);
typedef NVENCSTATUS (*PNVENCUNMAPINPUTRESOURCE)(void *encoder, NV_ENC_INPUT_PTR mappedInputBuffer);
typedef NVENCSTATUS (*PNVENCDESTROYENCODER)(void *encoder);
typedef NVENCSTATUS (*PNVENCREGISTERRESOURCE)(void *encoder, NV_ENC_REGISTER_RESOURCE *registerResParams);
typedef NVENCSTATUS (*PNVENCUNREGISTERRESOURCE)(void *encoder, NV_ENC_REGISTERED_PTR registeredRes);
typedef NVENCSTATUS (*PNVENCRECONFIGUREENCODER)(void *encoder, NV_ENC_RECONFIGURE_PARAMS *reInitEncodeParams);
typedef const char *(*PNVENCGETLASTERROR)(void *encoder);

typedef struct _NV_ENCODE_API_FUNCTION_LIST {
    uint32_t                      version;
    uint32_t                      reserved;
    void                         *nvEncOpenEncodeSession;
    PNVENCGETENCODEGUIDCOUNT      nvEncGetEncodeGUIDCount;
    void                         *nvEncGetEncodeProfileGUIDCount;
    void                         *nvEncGetEncodeProfileGUIDs;
    PNVENCGETENCODEGUIDS          nvEncGetEncodeGUIDs;
    void                         *nvEncGetInputFormatCount;
    void                         *nvEncGetInputFormats;
    void                         *nvEncGetEncodeCaps;
    void                         *nvEncGetEncodePresetCount;
    void                         *nvEncGetEncodePresetGUIDs;
    void                         *nvEncGetEncodePresetConfig;
    PNVENCINITIALIZEENCODER       nvEncInitializeEncoder;
    void                         *nvEncCreateInputBuffer;
    void                         *nvEncDestroyInputBuffer;
    PNVENCCREATEBITSTREAMBUFFER   nvEncCreateBitstreamBuffer;
    PNVENCDESTROYBITSTREAMBUFFER  nvEncDestroyBitstreamBuffer;
    PNVENCENCODEPICTURE           nvEncEncodePicture;
    PNVENCLOCKBITSTREAM           nvEncLockBitstream;
    PNVENCUNLOCKBITSTREAM         nvEncUnlockBitstream;
    void                         *nvEncLockInputBuffer;
    void                         *nvEncUnlockInputBuffer;
    void                         *nvEncGetEncodeStats;
    void                         *nvEncGetSequenceParams;
    void                         *nvEncRegisterAsyncEvent;
    void                         *nvEncUnregisterAsyncEvent;
    PNVENCMAPINPUTRESOURCE        nvEncMapInputResource;
    PNVENCUNMAPINPUTRESOURCE      nvEncUnmapInputResource;
    PNVENCDESTROYENCODER          nvEncDestroyEncoder;
    void                         *nvEncInvalidateRefFrames;
    PNVENCOPENENCODESESSIONEX     nvEncOpenEncodeSessionEx;
    PNVENCREGISTERRESOURCE        nvEncRegisterResource;
    PNVENCUNREGISTERRESOURCE      nvEncUnregisterResource;
    PNVENCRECONFIGUREENCODER      nvEncReconfigureEncoder;
    void                         *reserved1;
    void                         *nvEncCreateMVBuffer;
    void                         *nvEncDestroyMVBuffer;
    void                         *nvEncRunMotionEstimationOnly;
    PNVENCGETLASTERROR            nvEncGetLastErrorString;
    void                         *nvEncSetIOCudaStreams;
    PNVENCGETENCODEPRESETCONFIGEX nvEncGetEncodePresetConfigEx;
    void                         *nvEncGetSequenceParamEx;
    void                         *reserved2[277];
} NV_ENCODE_API_FUNCTION_LIST;
#define NV_ENCODE_API_FUNCTION_LIST_VER NVENCAPI_STRUCT_VERSION(2)

typedef NVENCSTATUS (*PFN_NvEncodeAPIGetMaxSupportedVersion)(uint32_t *version);
typedef NVENCSTATUS (*PFN_NvEncodeAPICreateInstance)(NV_ENCODE_API_FUNCTION_LIST *functionList);

#ifdef __cplusplus
}
#endif
