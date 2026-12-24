#pragma once

/* VA-VPP structures (va/va_vpp.h) */
#define VA_FILTER_SCALING_DEFAULT           0x00000000U
#define VA_FILTER_SCALING_FAST              0x00000100U
#define VA_SOURCE_RANGE_UNKNOWN             0
#define VA_SOURCE_RANGE_REDUCED             1
#define VA_SOURCE_RANGE_FULL                2

typedef struct _VARectangle {
    int16_t  x;
    int16_t  y;
    uint16_t width;
    uint16_t height;
} VARectangle;

typedef enum _VAProcColorStandardType {
    VAProcColorStandardNone       = 0,
    VAProcColorStandardBT601      = 1,
    VAProcColorStandardBT709      = 2,
    VAProcColorStandardSRGB       = 8,
    VAProcColorStandardExplicit   = 13,
} VAProcColorStandardType;

#define VA_MIRROR_NONE       0x00000000U
#define VA_MIRROR_HORIZONTAL 0x00000001U
#define VA_MIRROR_VERTICAL   0x00000002U

typedef enum _VAProcMode {
    VAProcDefaultMode     = 0,
    VAProcPowerSavingMode = 1,
    VAProcPerformanceMode = 2,
} VAProcMode;

typedef struct _VAProcColorProperties {
    uint8_t chroma_sample_location;
    uint8_t color_range;
    uint8_t colour_primaries;
    uint8_t transfer_characteristics;
    uint8_t matrix_coefficients;
    uint8_t reserved[3];
} VAProcColorProperties;

typedef struct _VABlendState {
    unsigned int flags;
    float        global_alpha;
    float        min_luma;
    float        max_luma;
} VABlendState;

typedef struct _VAProcPipelineParameterBuffer {
    VASurfaceID             surface;
    const VARectangle      *surface_region;
    VAProcColorStandardType surface_color_standard;
    const VARectangle      *output_region;
    uint32_t                output_background_color;
    VAProcColorStandardType output_color_standard;
    uint32_t                pipeline_flags;
    uint32_t                filter_flags;
    VABufferID             *filters;
    uint32_t                num_filters;
    VASurfaceID            *forward_references;
    uint32_t                num_forward_references;
    VASurfaceID            *backward_references;
    uint32_t                num_backward_references;
    uint32_t                rotation_state;
    const VABlendState     *blend_state;
    uint32_t                mirror_state;
    VASurfaceID            *additional_outputs;
    uint32_t                num_additional_outputs;
    uint32_t                input_surface_flag;
    uint32_t                output_surface_flag;
    VAProcColorProperties   input_color_properties;
    VAProcColorProperties   output_color_properties;
    VAProcMode              processing_mode;
    void                   *output_hdr_metadata;
#if defined(__AMD64__) || defined(__x86_64__) || defined(__amd64__) || defined(__LP64__)
    uint32_t                va_reserved[VA_PADDING_LARGE - 16];
#else
    uint32_t                va_reserved[VA_PADDING_LARGE - 13];
#endif
} VAProcPipelineParameterBuffer;
