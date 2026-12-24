#pragma once

#include <stdbool.h>
#include <stdint.h>

/* libx264 minimal ABI declarations */

#define TR_X264_CSP_I420 0x0002
#define TR_X264_TYPE_AUTO 0x0000
#define TR_X264_TYPE_IDR 0x0001
#define TR_X264_TYPE_I 0x0002
#define TR_X264_LOG_NONE (-1)

typedef struct tr_x264_t tr_x264_t;

typedef struct {
    int i_ref_idc;
    int i_type;
    int b_long_startcode;
    int i_first_mb;
    int i_last_mb;
    int i_payload;
    uint8_t *p_payload;
    int i_padding;
} tr_x264_nal_t;

typedef struct {
    int i_csp;
    int i_plane;
    int i_stride[4];
    uint8_t *plane[4];
} tr_x264_image_t;

typedef struct {
    uint32_t cpu;
    int i_threads;
    int i_lookahead_threads;
    int b_sliced_threads;
    int b_deterministic;
    int b_cpu_independent;
    int i_sync_lookahead;
    int i_width;
    int i_height;
    int i_csp;
    int i_bitdepth;
    int i_level_idc;
    int i_frame_total;
} tr_x264_param_head_t;

typedef union {
    tr_x264_param_head_t head;
    uint8_t raw[4096];
} tr_x264_param_buf_t;

typedef struct {
    int i_type;
    int i_qpplus1;
    int i_pic_struct;
    int b_keyframe;
    int64_t i_pts;
    int64_t i_dts;
    void *param;
    tr_x264_image_t img;
    uint8_t tail_pad[512];
} tr_x264_picture_t;

typedef int (*pfn_x264_param_default_preset)(void *param, const char *preset, const char *tune);
typedef int (*pfn_x264_param_parse)(void *param, const char *name, const char *value);
typedef int (*pfn_x264_param_apply_profile)(void *param, const char *profile);
typedef void (*pfn_x264_picture_init)(void *pic);
typedef tr_x264_t *(*pfn_x264_encoder_open)(void *param);
typedef int (*pfn_x264_encoder_reconfig)(tr_x264_t *enc, void *param);
typedef int (*pfn_x264_encoder_encode)(tr_x264_t *enc, tr_x264_nal_t **pp_nal, int *pi_nal,
                                       void *pic_in, void *pic_out);
typedef void (*pfn_x264_encoder_close)(tr_x264_t *enc);

/* libopenh264 minimal ABI declarations */

#define TR_WELS_MAX_SPATIAL_LAYERS 4
#define TR_WELS_MAX_LAYER_NUM_OF_FRAME 128
#define TR_WELS_MAX_SLICES_NUM_TMP 35

#define TR_WELS_VIDEO_FORMAT_I420 23
#define TR_WELS_USAGE_CAMERA_REAL_TIME 0
#define TR_WELS_RC_BITRATE_MODE 1
#define TR_WELS_COMPLEXITY_LOW 0
#define TR_WELS_SPS_PPS_CONSTANT_ID 0
#define TR_WELS_SM_SINGLE_SLICE 0
#define TR_WELS_LOG_QUIET 0
#define TR_WELS_LOG_ERROR 1
#define TR_WELS_SPATIAL_LAYER_0 0

#define TR_WELS_OPT_DATAFORMAT 0
#define TR_WELS_OPT_BITRATE 5
#define TR_WELS_OPT_MAX_BITRATE 6
#define TR_WELS_OPT_TRACE_LEVEL 25

#define TR_WELS_FRAME_INVALID 0
#define TR_WELS_FRAME_IDR 1
#define TR_WELS_FRAME_I 2
#define TR_WELS_FRAME_P 3
#define TR_WELS_FRAME_SKIP 4

typedef struct {
    int uiSliceMode;
    unsigned int uiSliceNum;
    unsigned int uiSliceMbNum[TR_WELS_MAX_SLICES_NUM_TMP];
    unsigned int uiSliceSizeConstraint;
} tr_wels_slice_arg_t;

typedef struct {
    int iVideoWidth;
    int iVideoHeight;
    float fFrameRate;
    int iSpatialBitrate;
    int iMaxSpatialBitrate;
    int uiProfileIdc;
    int uiLevelIdc;
    int iDLayerQp;
    tr_wels_slice_arg_t sSliceArgument;
    bool bVideoSignalTypePresent;
    unsigned char uiVideoFormat;
    bool bFullRange;
    bool bColorDescriptionPresent;
    unsigned char uiColorPrimaries;
    unsigned char uiTransferCharacteristics;
    unsigned char uiColorMatrix;
    bool bAspectRatioPresent;
    int eAspectRatio;
    unsigned short sAspectRatioExtWidth;
    unsigned short sAspectRatioExtHeight;
} tr_wels_spatial_layer_t;

typedef struct {
    int iUsageType;
    int iPicWidth;
    int iPicHeight;
    int iTargetBitrate;
    int iRCMode;
    float fMaxFrameRate;
    int iTemporalLayerNum;
    int iSpatialLayerNum;
    tr_wels_spatial_layer_t sSpatialLayers[TR_WELS_MAX_SPATIAL_LAYERS];
    int iComplexityMode;
    unsigned int uiIntraPeriod;
    int iNumRefFrame;
    int eSpsPpsIdStrategy;
    bool bPrefixNalAddingCtrl;
    bool bEnableSSEI;
    bool bSimulcastAVC;
    int iPaddingFlag;
    int iEntropyCodingModeFlag;
    bool bEnableFrameSkip;
    int iMaxBitrate;
    int iMaxQp;
    int iMinQp;
    unsigned int uiMaxNalSize;
    bool bEnableLongTermReference;
    int iLTRRefNum;
    unsigned int iLtrMarkPeriod;
    unsigned short iMultipleThreadIdc;
    bool bUseLoadBalancing;
    int iLoopFilterDisableIdc;
    int iLoopFilterAlphaC0Offset;
    int iLoopFilterBetaOffset;
    bool bEnableDenoise;
    bool bEnableBackgroundDetection;
    bool bEnableAdaptiveQuant;
    bool bEnableFrameCroppingFlag;
    bool bEnableSceneChangeDetect;
    bool bIsLosslessLink;
    bool bFixRCOverShoot;
    int iIdrBitrateRatio;
    bool bPsnrY;
    bool bPsnrU;
    bool bPsnrV;
} tr_wels_enc_param_ext_t;

typedef union {
    tr_wels_enc_param_ext_t ext;
    uint8_t raw[4096];
} tr_wels_param_buf_t;

typedef struct {
    unsigned int uMajor;
    unsigned int uMinor;
    unsigned int uRevision;
    unsigned int uReserved;
} tr_wels_version_t;

typedef struct {
    unsigned char uiTemporalId;
    unsigned char uiSpatialId;
    unsigned char uiQualityId;
    int eFrameType;
    unsigned char uiLayerType;
    int iSubSeqId;
    int iNalCount;
    int *pNalLengthInByte;
    unsigned char *pBsBuf;
} tr_wels_layer_bs_v23_t;

typedef struct {
    int iLayerNum;
    tr_wels_layer_bs_v23_t sLayerInfo[TR_WELS_MAX_LAYER_NUM_OF_FRAME];
    int eFrameType;
    int iFrameSizeInBytes;
    long long uiTimeStamp;
} tr_wels_frame_bs_v23_t;

typedef struct {
    unsigned char uiTemporalId;
    unsigned char uiSpatialId;
    unsigned char uiQualityId;
    int eFrameType;
    unsigned char uiLayerType;
    int iSubSeqId;
    int iNalCount;
    int *pNalLengthInByte;
    unsigned char *pBsBuf;
    float rPsnr[3];
} tr_wels_layer_bs_v24_t;

typedef struct {
    int iLayerNum;
    tr_wels_layer_bs_v24_t sLayerInfo[TR_WELS_MAX_LAYER_NUM_OF_FRAME];
    int eFrameType;
    int iFrameSizeInBytes;
    long long uiTimeStamp;
} tr_wels_frame_bs_v24_t;

typedef union {
    tr_wels_frame_bs_v23_t v23;
    tr_wels_frame_bs_v24_t v24;
} tr_wels_frame_bs_buf_t;

static inline bool tr_wels_version_has_psnr(unsigned int major, unsigned int minor) {
    return (major > 2U) || (major == 2U && minor >= 6U);
}

typedef struct {
    int iColorFormat;
    int iStride[4];
    unsigned char *pData[4];
    int iPicWidth;
    int iPicHeight;
    long long uiTimeStamp;
    bool bPsnrY;
    bool bPsnrU;
    bool bPsnrV;
} tr_wels_src_pic_t;

typedef struct {
    int iLayer;
    int iBitrate;
} tr_wels_bitrate_info_t;

typedef struct tr_wels_encoder_vtbl tr_wels_encoder_vtbl_t;
typedef const tr_wels_encoder_vtbl_t *tr_wels_encoder_t;

struct tr_wels_encoder_vtbl {
    int (*Initialize)(tr_wels_encoder_t *self, const void *param);
    int (*InitializeExt)(tr_wels_encoder_t *self, const tr_wels_enc_param_ext_t *param);
    int (*GetDefaultParams)(tr_wels_encoder_t *self, tr_wels_enc_param_ext_t *param);
    int (*Uninitialize)(tr_wels_encoder_t *self);
    int (*EncodeFrame)(tr_wels_encoder_t *self, const tr_wels_src_pic_t *src, void *bs);
    int (*EncodeParameterSets)(tr_wels_encoder_t *self, void *bs);
    int (*ForceIntraFrame)(tr_wels_encoder_t *self, bool bIDR, int iLayerId);
    int (*SetOption)(tr_wels_encoder_t *self, int option_id, void *option);
    int (*GetOption)(tr_wels_encoder_t *self, int option_id, void *option);
};

typedef int (*pfn_wels_create_encoder)(tr_wels_encoder_t **pp_enc);
typedef void (*pfn_wels_destroy_encoder)(tr_wels_encoder_t *p_enc);
typedef tr_wels_version_t (*pfn_wels_get_codec_version)(void);
typedef void (*pfn_wels_get_codec_version_ex)(tr_wels_version_t *p_ver);

/* Pixel format conversion helper (tr_sw_csc.c) */
int tr_sw_frame_to_i420(const tr_frame_t *frame, uint32_t dst_w, uint32_t dst_h,
                        uint8_t *y_plane, uint32_t y_stride,
                        uint8_t *u_plane, uint8_t *v_plane, uint32_t uv_stride);
