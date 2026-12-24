#pragma once

#include "tr_encoder.h"
#include "tr_vaapi_abi.h"

#include <pthread.h>

#define TR_VAAPI_DMABUF_CACHE_SIZE 4

typedef struct {
    int         fd;
    uint64_t    id;
    uint32_t    width;
    uint32_t    height;
    uint32_t    stride;
    uint32_t    drm_format;
    uint64_t    drm_modifier;
    uint32_t    num_planes;
    int         plane_fds[TR_FRAME_MAX_PLANES];
    uint32_t    plane_offsets[TR_FRAME_MAX_PLANES];
    uint32_t    plane_strides[TR_FRAME_MAX_PLANES];
    VASurfaceID surface;
    uint64_t    last_used;
} va_dmabuf_cache_entry_t;

typedef struct {
    void *va_so;
    void *va_drm_so;

    PFN_vaGetDisplayDRM          vaGetDisplayDRM;
    PFN_vaInitialize             vaInitialize;
    PFN_vaTerminate              vaTerminate;
    PFN_vaErrorStr               vaErrorStr;
    PFN_vaQueryVendorString      vaQueryVendorString;
    PFN_vaSetErrorCallback       vaSetErrorCallback;
    PFN_vaSetInfoCallback        vaSetInfoCallback;

    PFN_vaMaxNumProfiles         vaMaxNumProfiles;
    PFN_vaQueryConfigProfiles    vaQueryConfigProfiles;
    PFN_vaMaxNumEntrypoints      vaMaxNumEntrypoints;
    PFN_vaQueryConfigEntrypoints vaQueryConfigEntrypoints;
    PFN_vaGetConfigAttributes    vaGetConfigAttributes;
    PFN_vaCreateConfig           vaCreateConfig;
    PFN_vaDestroyConfig          vaDestroyConfig;

    PFN_vaCreateSurfaces         vaCreateSurfaces;
    PFN_vaDestroySurfaces        vaDestroySurfaces;
    PFN_vaSyncSurface            vaSyncSurface;

    PFN_vaCreateContext          vaCreateContext;
    PFN_vaDestroyContext         vaDestroyContext;

    PFN_vaCreateBuffer           vaCreateBuffer;
    PFN_vaMapBuffer              vaMapBuffer;
    PFN_vaUnmapBuffer            vaUnmapBuffer;
    PFN_vaDestroyBuffer          vaDestroyBuffer;

    PFN_vaBeginPicture           vaBeginPicture;
    PFN_vaRenderPicture          vaRenderPicture;
    PFN_vaEndPicture             vaEndPicture;

    PFN_vaMaxNumImageFormats     vaMaxNumImageFormats;
    PFN_vaQueryImageFormats      vaQueryImageFormats;
    PFN_vaDeriveImage            vaDeriveImage;
    PFN_vaCreateImage            vaCreateImage;
    PFN_vaDestroyImage           vaDestroyImage;
    PFN_vaPutImage               vaPutImage;
} vaapi_libs_t;

typedef struct {
    uint8_t  log2_min_luma_cb_size_minus3;
    uint8_t  log2_diff_max_min_luma_cb_size;
    uint8_t  log2_min_luma_tb_size_minus2;
    uint8_t  log2_diff_max_min_luma_tb_size;
    uint8_t  max_transform_hierarchy_depth_inter;
    uint8_t  max_transform_hierarchy_depth_intra;
    uint8_t  diff_cu_qp_delta_depth;
    uint8_t  ctu_log2;
    uint32_t ctu_size;
    uint32_t min_cb_size;
} tr_vaapi_hevc_geom_t;

typedef struct tr_vaapi_ctx {
    pthread_mutex_t lock;
    vaapi_libs_t    libs;

    int          drm_fd;
    VADisplay    dpy;
    VAConfigID   enc_cfg_id;
    VAContextID  enc_ctx_id;

    VAConfigID   vpp_cfg_id;
    VAContextID  vpp_ctx_id;
    bool         vpp_ready;

    VAProfile    va_profile;
    VAEntrypoint va_entrypoint;
    uint32_t     rc_mode;
    uint32_t     packed_hdr_caps;

    VASurfaceID  input_surface;
    VASurfaceID  recon_surfaces[2];
    VABufferID   coded_buf;

    va_dmabuf_cache_entry_t dmabuf_cache[TR_VAAPI_DMABUF_CACHE_SIZE];
    uint64_t                dmabuf_cache_seq;

    VAImage      upload_image;
    bool         has_upload_image;
    bool         derive_image_disabled;

    tr_codec_t   codec;
    uint32_t     width;
    uint32_t     height;
    uint32_t     enc_w;
    uint32_t     enc_h;
    uint32_t     max_pic_w;
    uint32_t     max_pic_h;
    uint32_t     aligned_w;
    uint32_t     aligned_h;
    uint32_t     fps;
    uint32_t     bitrate_bps;
    bool         bitrate_dirty;
    uint8_t      h264_profile_idc;
    uint8_t      level_idc;
    tr_vaapi_hevc_geom_t hevc_geom;
    bool         hevc_amp_enabled;
    bool         is_intel_ihd;
    char         backend_tag[24];

    uint32_t     frame_num;
    int32_t      poc;
    uint16_t     idr_pic_id;
    int          cur_recon_idx;
    int          ref_recon_idx;
    uint32_t     prev_frame_num;
    int32_t      prev_poc;
    bool         first_frame;
    bool         has_ref;

    uint8_t     *pkt_buf;
    size_t       pkt_cap;

    tr_packet_cb on_pkt;
    void        *userdata;
} tr_vaapi_ctx_t;

bool tr_vaapi_load_libs(vaapi_libs_t *l);
void tr_vaapi_unload_libs(vaapi_libs_t *l);
bool tr_vaapi_open_display(const vaapi_libs_t *l, tr_codec_t codec, uint8_t h264_profile_idc,
                           int preferred_render_idx,
                           int *out_fd, VADisplay *out_dpy,
                           VAProfile *out_profile, VAEntrypoint *out_ep,
                           uint32_t *out_rc, uint32_t *out_packed);

int tr_vaapi_upload_shm_to_nv12(tr_vaapi_ctx_t *enc, const tr_frame_t *frame);
int tr_vaapi_import_dmabuf_via_vpp(tr_vaapi_ctx_t *enc, const tr_frame_t *frame);
void tr_vaapi_dmabuf_cache_clear(tr_vaapi_ctx_t *enc);

void tr_vaapi_hevc_select_geom(uint32_t block_sizes_attr, VAEntrypoint entrypoint,
                               const char *vendor, tr_vaapi_hevc_geom_t *out);
bool tr_vaapi_hevc_select_amp(uint32_t features_attr);

int tr_vaapi_build_h264_buffers(tr_vaapi_ctx_t *enc, bool is_idr,
                                VABufferID *bufs, int *nbufs, int max_bufs);
int tr_vaapi_build_hevc_buffers(tr_vaapi_ctx_t *enc, bool is_idr,
                                VABufferID *bufs, int *nbufs, int max_bufs);

size_t tr_vaapi_pack_h264_sps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap);
size_t tr_vaapi_pack_h264_pps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap);
size_t tr_vaapi_pack_h264_slice_hdr(const tr_vaapi_ctx_t *enc, bool is_idr,
                                    uint8_t *out, size_t out_cap, uint32_t *out_bits);
size_t tr_vaapi_pack_hevc_vps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap);
size_t tr_vaapi_pack_hevc_sps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap);
size_t tr_vaapi_pack_hevc_pps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap);
size_t tr_vaapi_pack_hevc_slice_hdr(const tr_vaapi_ctx_t *enc, bool is_idr,
                                    uint8_t *out, size_t out_cap, uint32_t *out_bits);
