#pragma once

/*
 * Minimal vendored libva 2.x / libva-drm ABI definitions for runtime dlopen()
 * against libva.so.2 and libva-drm.so.2 on Linux (Intel iHD / QSV, AMD radeonsi / VCN).
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void *VADisplay;
typedef int VAStatus;
typedef unsigned int VAGenericID;
typedef VAGenericID VAConfigID;
typedef VAGenericID VAContextID;
typedef VAGenericID VASurfaceID;
typedef VAGenericID VABufferID;
typedef VAGenericID VAImageID;

typedef void (*VAGenericFunc)(void);
typedef void (*VAMessageCallback)(void *user_context, const char *message);

#define VA_STATUS_SUCCESS                   0x00000000
#define VA_STATUS_ERROR_ENCODING_ERROR      0x00000018
#define VA_INVALID_ID                       0xffffffffU
#define VA_INVALID_SURFACE                  VA_INVALID_ID
#define VA_ATTRIB_NOT_SUPPORTED             0x80000000U

#define VA_PADDING_LOW                      4
#define VA_PADDING_MEDIUM                   8
#define VA_PADDING_HIGH                     16
#define VA_PADDING_LARGE                    32

/* Profiles */
typedef enum {
    VAProfileNone                    = -1,
    VAProfileH264Main                = 6,
    VAProfileH264High                = 7,
    VAProfileH264ConstrainedBaseline = 13,
    VAProfileHEVCMain                = 17,
} VAProfile;

/* Entrypoints */
typedef enum {
    VAEntrypointEncSlice   = 6,
    VAEntrypointEncSliceLP = 8,
    VAEntrypointVideoProc  = 10,
} VAEntrypoint;

/* Config attributes */
typedef enum {
    VAConfigAttribRTFormat          = 0,
    VAConfigAttribRateControl       = 5,
    VAConfigAttribEncPackedHeaders  = 10,
    VAConfigAttribEncMaxRefFrames   = 13,
    VAConfigAttribMaxPictureWidth   = 18,
    VAConfigAttribMaxPictureHeight  = 19,
    VAConfigAttribEncHEVCFeatures   = 50,
    VAConfigAttribEncHEVCBlockSizes = 51,
} VAConfigAttribType;

#define VA_FEATURE_NOT_SUPPORTED            0U
#define VA_FEATURE_SUPPORTED                1U
#define VA_FEATURE_REQUIRED                 2U

typedef union _VAConfigAttribValEncHEVCFeatures {
    struct {
        uint32_t separate_colour_planes    : 2;
        uint32_t scaling_lists             : 2;
        uint32_t amp                       : 2;
        uint32_t sao                       : 2;
        uint32_t pcm                       : 2;
        uint32_t temporal_mvp              : 2;
        uint32_t strong_intra_smoothing    : 2;
        uint32_t dependent_slices          : 2;
        uint32_t sign_data_hiding          : 2;
        uint32_t constrained_intra_pred    : 2;
        uint32_t transform_skip            : 2;
        uint32_t cu_qp_delta               : 2;
        uint32_t weighted_prediction       : 2;
        uint32_t transquant_bypass         : 2;
        uint32_t deblocking_filter_disable : 2;
        uint32_t reserved                  : 2;
    } bits;
    uint32_t value;
} VAConfigAttribValEncHEVCFeatures;

_Static_assert(sizeof(VAConfigAttribValEncHEVCFeatures) == sizeof(uint32_t),
               "VAConfigAttribValEncHEVCFeatures must be 32 bits");

typedef union _VAConfigAttribValEncHEVCBlockSizes {
    struct {
        uint32_t log2_max_coding_tree_block_size_minus3    : 2;
        uint32_t log2_min_coding_tree_block_size_minus3    : 2;
        uint32_t log2_min_luma_coding_block_size_minus3    : 2;
        uint32_t log2_max_luma_transform_block_size_minus2 : 2;
        uint32_t log2_min_luma_transform_block_size_minus2 : 2;
        uint32_t max_max_transform_hierarchy_depth_inter   : 2;
        uint32_t min_max_transform_hierarchy_depth_inter   : 2;
        uint32_t max_max_transform_hierarchy_depth_intra   : 2;
        uint32_t min_max_transform_hierarchy_depth_intra   : 2;
        uint32_t log2_max_pcm_coding_block_size_minus3     : 2;
        uint32_t log2_min_pcm_coding_block_size_minus3     : 2;
        uint32_t reserved                                  : 10;
    } bits;
    uint32_t value;
} VAConfigAttribValEncHEVCBlockSizes;

_Static_assert(sizeof(VAConfigAttribValEncHEVCBlockSizes) == sizeof(uint32_t),
               "VAConfigAttribValEncHEVCBlockSizes must be 32 bits");

typedef struct _VAConfigAttrib {
    VAConfigAttribType type;
    uint32_t           value;
} VAConfigAttrib;

/* RT formats */
#define VA_RT_FORMAT_YUV420                 0x00000001U
#define VA_RT_FORMAT_RGB32                  0x00020000U

/* Rate control modes */
#define VA_RC_NONE                          0x00000001U
#define VA_RC_CBR                           0x00000002U
#define VA_RC_VBR                           0x00000004U
#define VA_RC_CQP                           0x00000010U

/* Packed header capability flags */
#define VA_ENC_PACKED_HEADER_NONE           0x00000000U
#define VA_ENC_PACKED_HEADER_SEQUENCE       0x00000001U
#define VA_ENC_PACKED_HEADER_PICTURE        0x00000002U
#define VA_ENC_PACKED_HEADER_SLICE          0x00000004U
#define VA_ENC_PACKED_HEADER_MISC           0x00000008U
#define VA_ENC_PACKED_HEADER_RAW_DATA       0x00000010U

/* Generic values & surface attributes */
typedef enum {
    VAGenericValueTypeInteger = 1,
    VAGenericValueTypeFloat   = 2,
    VAGenericValueTypePointer = 3,
    VAGenericValueTypeFunc    = 4,
} VAGenericValueType;

typedef struct _VAGenericValue {
    VAGenericValueType type;
    union {
        int32_t       i;
        float         f;
        void         *p;
        VAGenericFunc fn;
    } value;
} VAGenericValue;

typedef enum {
    VASurfaceAttribNone                      = 0,
    VASurfaceAttribPixelFormat               = 1,
    VASurfaceAttribMinWidth                  = 2,
    VASurfaceAttribMaxWidth                  = 3,
    VASurfaceAttribMinHeight                 = 4,
    VASurfaceAttribMaxHeight                 = 5,
    VASurfaceAttribMemoryType                = 6,
    VASurfaceAttribExternalBufferDescriptor  = 7,
    VASurfaceAttribUsageHint                 = 8,
    VASurfaceAttribDRMFormatModifiers        = 9,
} VASurfaceAttribType;

#define VA_SURFACE_ATTRIB_GETTABLE               0x00000001U
#define VA_SURFACE_ATTRIB_SETTABLE               0x00000002U

#define VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME     0x20000000U
#define VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2   0x40000000U

typedef struct _VASurfaceAttrib {
    VASurfaceAttribType type;
    uint32_t            flags;
    VAGenericValue      value;
} VASurfaceAttrib;

/* DRM PRIME v2 external surface descriptor (va/va_drmcommon.h) */
typedef struct _VADRMPRIMESurfaceDescriptor {
    uint32_t fourcc;
    uint32_t width;
    uint32_t height;
    uint32_t num_objects;
    struct {
        int      fd;
        uint32_t size;
        uint64_t drm_format_modifier;
    } objects[4];
    uint32_t num_layers;
    struct {
        uint32_t drm_format;
        uint32_t num_planes;
        uint32_t object_index[4];
        uint32_t offset[4];
        uint32_t pitch[4];
    } layers[4];
} VADRMPRIMESurfaceDescriptor;

/* VA FourCC constants */
#define VA_FOURCC_NV12                      0x3231564EU
#define VA_FOURCC_RGBA                      0x41424752U
#define VA_FOURCC_RGBX                      0x58424752U
#define VA_FOURCC_BGRA                      0x41524742U
#define VA_FOURCC_BGRX                      0x58524742U
#define VA_FOURCC_ARGB                      0x42475241U
#define VA_FOURCC_XRGB                      0x42475258U

/* Images */
typedef struct _VAImageFormat {
    uint32_t fourcc;
    uint32_t byte_order;
    uint32_t bits_per_pixel;
    uint32_t depth;
    uint32_t red_mask;
    uint32_t green_mask;
    uint32_t blue_mask;
    uint32_t alpha_mask;
    uint32_t va_reserved[VA_PADDING_LOW];
} VAImageFormat;

typedef struct _VAImage {
    VAImageID     image_id;
    VAImageFormat format;
    VABufferID    buf;
    uint16_t      width;
    uint16_t      height;
    uint32_t      data_size;
    uint32_t      num_planes;
    uint32_t      pitches[3];
    uint32_t      offsets[3];
    int32_t       num_palette_entries;
    int32_t       entry_bytes;
    int8_t        component_order[4];
    uint32_t      va_reserved[VA_PADDING_LOW];
} VAImage;

/* Context flags */
#define VA_PROGRESSIVE                      0x1

/* Buffer types */
typedef enum {
    VAEncCodedBufferType                 = 21,
    VAEncSequenceParameterBufferType     = 22,
    VAEncPictureParameterBufferType      = 23,
    VAEncSliceParameterBufferType        = 24,
    VAEncPackedHeaderParameterBufferType = 25,
    VAEncPackedHeaderDataBufferType      = 26,
    VAEncMiscParameterBufferType         = 27,
    VAProcPipelineParameterBufferType    = 41,
} VABufferType;

/* Coded bitstream output segment */
typedef struct _VACodedBufferSegment {
    uint32_t size;
    uint32_t bit_offset;
    uint32_t status;
    uint32_t reserved;
    void    *buf;
    void    *next;
    uint32_t va_reserved[VA_PADDING_LOW];
} VACodedBufferSegment;

/* Packed headers */
typedef enum {
    VAEncPackedHeaderSequence = 1,
    VAEncPackedHeaderPicture  = 2,
    VAEncPackedHeaderSlice    = 3,
    VAEncPackedHeaderRawData  = 4,
} VAEncPackedHeaderType;

typedef struct _VAEncPackedHeaderParameterBuffer {
    uint32_t type;
    uint32_t bit_length;
    uint8_t  has_emulation_bytes;
    uint32_t va_reserved[VA_PADDING_LOW];
} VAEncPackedHeaderParameterBuffer;

/* Misc encoder parameters */
typedef enum {
    VAEncMiscParameterTypeFrameRate   = 0,
    VAEncMiscParameterTypeRateControl = 1,
    VAEncMiscParameterTypeHRD         = 5,
} VAEncMiscParameterType;

typedef struct _VAEncMiscParameterBuffer {
    VAEncMiscParameterType type;
    uint32_t               data[];
} VAEncMiscParameterBuffer;

typedef struct _VAEncMiscParameterRateControl {
    uint32_t bits_per_second;
    uint32_t target_percentage;
    uint32_t window_size;
    uint32_t initial_qp;
    uint32_t min_qp;
    uint32_t basic_unit_size;
    union {
        struct {
            uint32_t reset                  : 1;
            uint32_t disable_frame_skip     : 1;
            uint32_t disable_bit_stuffing   : 1;
            uint32_t mb_rate_control        : 4;
            uint32_t temporal_id            : 8;
            uint32_t cfs_I_frames           : 1;
            uint32_t enable_parallel_brc    : 1;
            uint32_t enable_dynamic_scaling : 1;
            uint32_t frame_tolerance_mode   : 2;
            uint32_t reserved               : 12;
        } bits;
        uint32_t value;
    } rc_flags;
    uint32_t ICQ_quality_factor;
    uint32_t max_qp;
    uint32_t quality_factor;
    uint32_t target_frame_size;
    uint32_t va_reserved[VA_PADDING_LOW];
} VAEncMiscParameterRateControl;

typedef struct _VAEncMiscParameterHRD {
    uint32_t initial_buffer_fullness;
    uint32_t buffer_size;
    uint32_t va_reserved[VA_PADDING_LOW];
} VAEncMiscParameterHRD;

typedef struct _VAEncMiscParameterFrameRate {
    uint32_t framerate;
    union {
        struct {
            uint32_t temporal_id : 8;
            uint32_t reserved    : 24;
        } bits;
        uint32_t value;
    } framerate_flags;
    uint32_t va_reserved[VA_PADDING_LOW];
} VAEncMiscParameterFrameRate;

/* H.264 encode structures (va/va_enc_h264.h) */
#define VA_PICTURE_H264_INVALID              0x00000001U
#define VA_PICTURE_H264_SHORT_TERM_REFERENCE 0x00000008U

typedef struct _VAPictureH264 {
    VASurfaceID picture_id;
    uint32_t    frame_idx;
    uint32_t    flags;
    int32_t     TopFieldOrderCnt;
    int32_t     BottomFieldOrderCnt;
    uint32_t    va_reserved[VA_PADDING_LOW];
} VAPictureH264;

typedef struct _VAEncSequenceParameterBufferH264 {
    uint8_t  seq_parameter_set_id;
    uint8_t  level_idc;
    uint32_t intra_period;
    uint32_t intra_idr_period;
    uint32_t ip_period;
    uint32_t bits_per_second;
    uint32_t max_num_ref_frames;
    uint16_t picture_width_in_mbs;
    uint16_t picture_height_in_mbs;
    union {
        struct {
            uint32_t chroma_format_idc                 : 2;
            uint32_t frame_mbs_only_flag               : 1;
            uint32_t mb_adaptive_frame_field_flag      : 1;
            uint32_t seq_scaling_matrix_present_flag   : 1;
            uint32_t direct_8x8_inference_flag         : 1;
            uint32_t log2_max_frame_num_minus4         : 4;
            uint32_t pic_order_cnt_type                : 2;
            uint32_t log2_max_pic_order_cnt_lsb_minus4 : 4;
            uint32_t delta_pic_order_always_zero_flag  : 1;
        } bits;
        uint32_t value;
    } seq_fields;
    uint8_t  bit_depth_luma_minus8;
    uint8_t  bit_depth_chroma_minus8;
    uint8_t  num_ref_frames_in_pic_order_cnt_cycle;
    int32_t  offset_for_non_ref_pic;
    int32_t  offset_for_top_to_bottom_field;
    int32_t  offset_for_ref_frame[256];
    uint8_t  frame_cropping_flag;
    uint32_t frame_crop_left_offset;
    uint32_t frame_crop_right_offset;
    uint32_t frame_crop_top_offset;
    uint32_t frame_crop_bottom_offset;
    uint8_t  vui_parameters_present_flag;
    union {
        struct {
            uint32_t aspect_ratio_info_present_flag          : 1;
            uint32_t timing_info_present_flag                : 1;
            uint32_t bitstream_restriction_flag              : 1;
            uint32_t log2_max_mv_length_horizontal           : 5;
            uint32_t log2_max_mv_length_vertical             : 5;
            uint32_t fixed_frame_rate_flag                   : 1;
            uint32_t low_delay_hrd_flag                      : 1;
            uint32_t motion_vectors_over_pic_boundaries_flag : 1;
            uint32_t reserved                                : 16;
        } bits;
        uint32_t value;
    } vui_fields;
    uint8_t  aspect_ratio_idc;
    uint32_t sar_width;
    uint32_t sar_height;
    uint32_t num_units_in_tick;
    uint32_t time_scale;
    uint32_t va_reserved[VA_PADDING_LOW];
} VAEncSequenceParameterBufferH264;

typedef struct _VAEncPictureParameterBufferH264 {
    VAPictureH264 CurrPic;
    VAPictureH264 ReferenceFrames[16];
    VABufferID    coded_buf;
    uint8_t       pic_parameter_set_id;
    uint8_t       seq_parameter_set_id;
    uint8_t       last_picture;
    uint16_t      frame_num;
    uint8_t       pic_init_qp;
    uint8_t       num_ref_idx_l0_active_minus1;
    uint8_t       num_ref_idx_l1_active_minus1;
    int8_t        chroma_qp_index_offset;
    int8_t        second_chroma_qp_index_offset;
    union {
        struct {
            uint32_t idr_pic_flag                           : 1;
            uint32_t reference_pic_flag                     : 2;
            uint32_t entropy_coding_mode_flag               : 1;
            uint32_t weighted_pred_flag                     : 1;
            uint32_t weighted_bipred_idc                    : 2;
            uint32_t constrained_intra_pred_flag            : 1;
            uint32_t transform_8x8_mode_flag                : 1;
            uint32_t deblocking_filter_control_present_flag : 1;
            uint32_t redundant_pic_cnt_present_flag         : 1;
            uint32_t pic_order_present_flag                 : 1;
            uint32_t pic_scaling_matrix_present_flag        : 1;
        } bits;
        uint32_t value;
    } pic_fields;
    uint32_t      va_reserved[VA_PADDING_LOW];
} VAEncPictureParameterBufferH264;

typedef struct _VAEncSliceParameterBufferH264 {
    uint32_t      macroblock_address;
    uint32_t      num_macroblocks;
    VABufferID    macroblock_info;
    uint8_t       slice_type;
    uint8_t       pic_parameter_set_id;
    uint16_t      idr_pic_id;
    uint16_t      pic_order_cnt_lsb;
    int32_t       delta_pic_order_cnt_bottom;
    int32_t       delta_pic_order_cnt[2];
    uint8_t       direct_spatial_mv_pred_flag;
    uint8_t       num_ref_idx_active_override_flag;
    uint8_t       num_ref_idx_l0_active_minus1;
    uint8_t       num_ref_idx_l1_active_minus1;
    VAPictureH264 RefPicList0[32];
    VAPictureH264 RefPicList1[32];
    uint8_t       luma_log2_weight_denom;
    uint8_t       chroma_log2_weight_denom;
    uint8_t       luma_weight_l0_flag;
    signed short  luma_weight_l0[32];
    signed short  luma_offset_l0[32];
    uint8_t       chroma_weight_l0_flag;
    signed short  chroma_weight_l0[32][2];
    signed short  chroma_offset_l0[32][2];
    uint8_t       luma_weight_l1_flag;
    signed short  luma_weight_l1[32];
    signed short  luma_offset_l1[32];
    uint8_t       chroma_weight_l1_flag;
    signed short  chroma_weight_l1[32][2];
    signed short  chroma_offset_l1[32][2];
    uint8_t       cabac_init_idc;
    int8_t        slice_qp_delta;
    uint8_t       disable_deblocking_filter_idc;
    int8_t        slice_alpha_c0_offset_div2;
    int8_t        slice_beta_offset_div2;
    uint32_t      va_reserved[VA_PADDING_LOW];
} VAEncSliceParameterBufferH264;

/* HEVC encode structures (va/va_enc_hevc.h) */
#define VA_PICTURE_HEVC_INVALID              0x00000001U
#define VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE   0x00000010U

typedef struct _VAPictureHEVC {
    VASurfaceID picture_id;
    int32_t     pic_order_cnt;
    uint32_t    flags;
    uint32_t    va_reserved[VA_PADDING_LOW];
} VAPictureHEVC;

typedef struct _VAEncSequenceParameterBufferHEVC {
    uint8_t  general_profile_idc;
    uint8_t  general_level_idc;
    uint8_t  general_tier_flag;
    uint32_t intra_period;
    uint32_t intra_idr_period;
    uint32_t ip_period;
    uint32_t bits_per_second;
    uint16_t pic_width_in_luma_samples;
    uint16_t pic_height_in_luma_samples;
    union {
        struct {
            uint32_t chroma_format_idc                   : 2;
            uint32_t separate_colour_plane_flag          : 1;
            uint32_t bit_depth_luma_minus8               : 3;
            uint32_t bit_depth_chroma_minus8             : 3;
            uint32_t scaling_list_enabled_flag           : 1;
            uint32_t strong_intra_smoothing_enabled_flag : 1;
            uint32_t amp_enabled_flag                    : 1;
            uint32_t sample_adaptive_offset_enabled_flag : 1;
            uint32_t pcm_enabled_flag                    : 1;
            uint32_t pcm_loop_filter_disabled_flag       : 1;
            uint32_t sps_temporal_mvp_enabled_flag       : 1;
            uint32_t low_delay_seq                       : 1;
            uint32_t hierachical_flag                    : 1;
            uint32_t reserved_bits                       : 14;
        } bits;
        uint32_t value;
    } seq_fields;
    uint8_t  log2_min_luma_coding_block_size_minus3;
    uint8_t  log2_diff_max_min_luma_coding_block_size;
    uint8_t  log2_min_transform_block_size_minus2;
    uint8_t  log2_diff_max_min_transform_block_size;
    uint8_t  max_transform_hierarchy_depth_inter;
    uint8_t  max_transform_hierarchy_depth_intra;
    uint32_t pcm_sample_bit_depth_luma_minus1;
    uint32_t pcm_sample_bit_depth_chroma_minus1;
    uint32_t log2_min_pcm_luma_coding_block_size_minus3;
    uint32_t log2_max_pcm_luma_coding_block_size_minus3;
    uint8_t  vui_parameters_present_flag;
    union {
        struct {
            uint32_t aspect_ratio_info_present_flag          : 1;
            uint32_t neutral_chroma_indication_flag          : 1;
            uint32_t field_seq_flag                          : 1;
            uint32_t vui_timing_info_present_flag            : 1;
            uint32_t bitstream_restriction_flag              : 1;
            uint32_t tiles_fixed_structure_flag              : 1;
            uint32_t motion_vectors_over_pic_boundaries_flag : 1;
            uint32_t restricted_ref_pic_lists_flag           : 1;
            uint32_t log2_max_mv_length_horizontal           : 5;
            uint32_t log2_max_mv_length_vertical             : 5;
        } bits;
        uint32_t value;
    } vui_fields;
    uint8_t  aspect_ratio_idc;
    uint32_t sar_width;
    uint32_t sar_height;
    uint32_t vui_num_units_in_tick;
    uint32_t vui_time_scale;
    uint16_t min_spatial_segmentation_idc;
    uint8_t  max_bytes_per_pic_denom;
    uint8_t  max_bits_per_min_cu_denom;
    union {
        struct {
            uint32_t palette_mode_enabled_flag : 1;
            uint32_t reserved                  : 31;
        } bits;
        uint32_t value;
    } scc_fields;
    uint32_t va_reserved[VA_PADDING_MEDIUM - 1];
} VAEncSequenceParameterBufferHEVC;

typedef struct _VAEncPictureParameterBufferHEVC {
    VAPictureHEVC decoded_curr_pic;
    VAPictureHEVC reference_frames[15];
    VABufferID    coded_buf;
    uint8_t       collocated_ref_pic_index;
    uint8_t       last_picture;
    uint8_t       pic_init_qp;
    uint8_t       diff_cu_qp_delta_depth;
    int8_t        pps_cb_qp_offset;
    int8_t        pps_cr_qp_offset;
    uint8_t       num_tile_columns_minus1;
    uint8_t       num_tile_rows_minus1;
    uint8_t       column_width_minus1[19];
    uint8_t       row_height_minus1[21];
    uint8_t       log2_parallel_merge_level_minus2;
    uint8_t       ctu_max_bitsize_allowed;
    uint8_t       num_ref_idx_l0_default_active_minus1;
    uint8_t       num_ref_idx_l1_default_active_minus1;
    uint8_t       slice_pic_parameter_set_id;
    uint8_t       nal_unit_type;
    union {
        struct {
            uint32_t idr_pic_flag                              : 1;
            uint32_t coding_type                               : 3;
            uint32_t reference_pic_flag                        : 1;
            uint32_t dependent_slice_segments_enabled_flag     : 1;
            uint32_t sign_data_hiding_enabled_flag             : 1;
            uint32_t constrained_intra_pred_flag               : 1;
            uint32_t transform_skip_enabled_flag               : 1;
            uint32_t cu_qp_delta_enabled_flag                  : 1;
            uint32_t weighted_pred_flag                        : 1;
            uint32_t weighted_bipred_flag                      : 1;
            uint32_t transquant_bypass_enabled_flag            : 1;
            uint32_t tiles_enabled_flag                        : 1;
            uint32_t entropy_coding_sync_enabled_flag          : 1;
            uint32_t loop_filter_across_tiles_enabled_flag     : 1;
            uint32_t pps_loop_filter_across_slices_enabled_flag: 1;
            uint32_t scaling_list_data_present_flag            : 1;
            uint32_t screen_content_flag                       : 1;
            uint32_t enable_gpu_weighted_prediction            : 1;
            uint32_t no_output_of_prior_pics_flag              : 1;
            uint32_t reserved                                  : 11;
        } bits;
        uint32_t value;
    } pic_fields;
    uint8_t       hierarchical_level_plus1;
    uint8_t       va_byte_reserved;
    union {
        struct {
            uint16_t pps_curr_pic_ref_enabled_flag : 1;
            uint16_t reserved                      : 15;
        } bits;
        uint16_t value;
    } scc_fields;
    uint32_t      va_reserved[VA_PADDING_HIGH - 1];
} VAEncPictureParameterBufferHEVC;

typedef struct _VAEncSliceParameterBufferHEVC {
    uint32_t      slice_segment_address;
    uint32_t      num_ctu_in_slice;
    uint8_t       slice_type;
    uint8_t       slice_pic_parameter_set_id;
    uint8_t       num_ref_idx_l0_active_minus1;
    uint8_t       num_ref_idx_l1_active_minus1;
    VAPictureHEVC ref_pic_list0[15];
    VAPictureHEVC ref_pic_list1[15];
    uint8_t       luma_log2_weight_denom;
    int8_t        delta_chroma_log2_weight_denom;
    int8_t        delta_luma_weight_l0[15];
    int8_t        luma_offset_l0[15];
    int8_t        delta_chroma_weight_l0[15][2];
    int8_t        chroma_offset_l0[15][2];
    int8_t        delta_luma_weight_l1[15];
    int8_t        luma_offset_l1[15];
    int8_t        delta_chroma_weight_l1[15][2];
    int8_t        chroma_offset_l1[15][2];
    uint8_t       max_num_merge_cand;
    int8_t        slice_qp_delta;
    int8_t        slice_cb_qp_offset;
    int8_t        slice_cr_qp_offset;
    int8_t        slice_beta_offset_div2;
    int8_t        slice_tc_offset_div2;
    union {
        struct {
            uint32_t last_slice_of_pic_flag                       : 1;
            uint32_t dependent_slice_segment_flag                 : 1;
            uint32_t colour_plane_id                              : 2;
            uint32_t slice_temporal_mvp_enabled_flag              : 1;
            uint32_t slice_sao_luma_flag                          : 1;
            uint32_t slice_sao_chroma_flag                        : 1;
            uint32_t num_ref_idx_active_override_flag             : 1;
            uint32_t mvd_l1_zero_flag                             : 1;
            uint32_t cabac_init_flag                              : 1;
            uint32_t slice_deblocking_filter_disabled_flag        : 2;
            uint32_t slice_loop_filter_across_slices_enabled_flag : 1;
            uint32_t collocated_from_l0_flag                      : 1;
        } bits;
        uint32_t value;
    } slice_fields;
    uint32_t      pred_weight_table_bit_offset;
    uint32_t      pred_weight_table_bit_length;
    uint32_t      va_reserved[VA_PADDING_MEDIUM - 2];
} VAEncSliceParameterBufferHEVC;

#include "tr_vaapi_abi_vpp.h"

/* Function pointer types for dlopen("libva.so.2") + dlopen("libva-drm.so.2") */
typedef VADisplay (*PFN_vaGetDisplayDRM)(int fd);
typedef VAStatus (*PFN_vaInitialize)(VADisplay dpy, int *major_version, int *minor_version);
typedef VAStatus (*PFN_vaTerminate)(VADisplay dpy);
typedef const char *(*PFN_vaErrorStr)(VAStatus error_status);
typedef const char *(*PFN_vaQueryVendorString)(VADisplay dpy);
typedef VAMessageCallback (*PFN_vaSetErrorCallback)(VADisplay dpy, VAMessageCallback cb, void *user_context);
typedef VAMessageCallback (*PFN_vaSetInfoCallback)(VADisplay dpy, VAMessageCallback cb, void *user_context);

typedef int (*PFN_vaMaxNumProfiles)(VADisplay dpy);
typedef VAStatus (*PFN_vaQueryConfigProfiles)(VADisplay dpy, VAProfile *profile_list, int *num_profiles);
typedef int (*PFN_vaMaxNumEntrypoints)(VADisplay dpy);
typedef VAStatus (*PFN_vaQueryConfigEntrypoints)(VADisplay dpy, VAProfile profile,
                                                 VAEntrypoint *entrypoint_list, int *num_entrypoints);
typedef VAStatus (*PFN_vaGetConfigAttributes)(VADisplay dpy, VAProfile profile, VAEntrypoint entrypoint,
                                              VAConfigAttrib *attrib_list, int num_attribs);
typedef VAStatus (*PFN_vaCreateConfig)(VADisplay dpy, VAProfile profile, VAEntrypoint entrypoint,
                                       VAConfigAttrib *attrib_list, int num_attribs, VAConfigID *config_id);
typedef VAStatus (*PFN_vaDestroyConfig)(VADisplay dpy, VAConfigID config_id);

typedef VAStatus (*PFN_vaCreateSurfaces)(VADisplay dpy, unsigned int format,
                                         unsigned int width, unsigned int height,
                                         VASurfaceID *surfaces, unsigned int num_surfaces,
                                         VASurfaceAttrib *attrib_list, unsigned int num_attribs);
typedef VAStatus (*PFN_vaDestroySurfaces)(VADisplay dpy, VASurfaceID *surfaces, int num_surfaces);
typedef VAStatus (*PFN_vaSyncSurface)(VADisplay dpy, VASurfaceID render_target);

typedef VAStatus (*PFN_vaCreateContext)(VADisplay dpy, VAConfigID config_id,
                                        int picture_width, int picture_height, int flag,
                                        VASurfaceID *render_targets, int num_render_targets,
                                        VAContextID *context);
typedef VAStatus (*PFN_vaDestroyContext)(VADisplay dpy, VAContextID context);

typedef VAStatus (*PFN_vaCreateBuffer)(VADisplay dpy, VAContextID context, VABufferType type,
                                       unsigned int size, unsigned int num_elements,
                                       void *data, VABufferID *buf_id);
typedef VAStatus (*PFN_vaMapBuffer)(VADisplay dpy, VABufferID buf_id, void **pbuf);
typedef VAStatus (*PFN_vaUnmapBuffer)(VADisplay dpy, VABufferID buf_id);
typedef VAStatus (*PFN_vaDestroyBuffer)(VADisplay dpy, VABufferID buffer_id);

typedef VAStatus (*PFN_vaBeginPicture)(VADisplay dpy, VAContextID context, VASurfaceID render_target);
typedef VAStatus (*PFN_vaRenderPicture)(VADisplay dpy, VAContextID context, VABufferID *buffers, int num_buffers);
typedef VAStatus (*PFN_vaEndPicture)(VADisplay dpy, VAContextID context);

typedef int (*PFN_vaMaxNumImageFormats)(VADisplay dpy);
typedef VAStatus (*PFN_vaQueryImageFormats)(VADisplay dpy, VAImageFormat *format_list, int *num_formats);
typedef VAStatus (*PFN_vaDeriveImage)(VADisplay dpy, VASurfaceID surface, VAImage *image);
typedef VAStatus (*PFN_vaCreateImage)(VADisplay dpy, VAImageFormat *format, int width, int height, VAImage *image);
typedef VAStatus (*PFN_vaDestroyImage)(VADisplay dpy, VAImageID image);
typedef VAStatus (*PFN_vaPutImage)(VADisplay dpy, VASurfaceID surface, VAImageID image,
                                   int src_x, int src_y, unsigned int src_width, unsigned int src_height,
                                   int dest_x, int dest_y, unsigned int dest_width, unsigned int dest_height);

#ifdef __cplusplus
}
#endif
