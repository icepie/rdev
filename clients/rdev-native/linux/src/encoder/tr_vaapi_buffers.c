#include "tr_vaapi_internal.h"

#include <stdio.h>
#include <string.h>

#define TR_VAAPI_GOP_LENGTH        36000U

/* Misc parameter wrappers matching VAEncMiscParameterBuffer layout */
typedef struct {
    VAEncMiscParameterType        type;
    VAEncMiscParameterRateControl param;
} va_misc_rc_t;

typedef struct {
    VAEncMiscParameterType type;
    VAEncMiscParameterHRD  param;
} va_misc_hrd_t;

typedef struct {
    VAEncMiscParameterType      type;
    VAEncMiscParameterFrameRate param;
} va_misc_fps_t;

static uint32_t compute_vbv_bits(uint32_t bitrate_bps) {
    uint32_t vbv = bitrate_bps / 4U;
    if (vbv < 65536U) {
        vbv = 65536U;
    }
    return vbv;
}

static int add_buffer(tr_vaapi_ctx_t *enc, VABufferType type,
                      const void *data, unsigned int size,
                      VABufferID *list, int *count, int max_count) {
    if (*count >= max_count) {
        return -1;
    }
    VABufferID id = VA_INVALID_ID;
    VAStatus st = enc->libs.vaCreateBuffer(enc->dpy, enc->enc_ctx_id, type,
                                           size, 1, (void *)data, &id);
    if (st != VA_STATUS_SUCCESS || id == VA_INVALID_ID) {
        fprintf(stderr, "[vaapi] vaCreateBuffer(type=%d, size=%u) failed: %d\n",
                (int)type, size, st);
        return -1;
    }
    list[(*count)++] = id;
    return 0;
}

static int add_packed_header_bits(tr_vaapi_ctx_t *enc, VAEncPackedHeaderType hdr_type,
                                  const uint8_t *data, size_t len, uint32_t bit_length,
                                  VABufferID *list, int *count, int max_count) {
    if (len == 0 || bit_length == 0) {
        return -1;
    }
    VAEncPackedHeaderParameterBuffer param;
    memset(&param, 0, sizeof(param));
    param.type                = (uint32_t)hdr_type;
    param.bit_length          = bit_length;
    param.has_emulation_bytes = 1;

    if (add_buffer(enc, VAEncPackedHeaderParameterBufferType,
                   &param, (unsigned int)sizeof(param), list, count, max_count) != 0) {
        return -1;
    }
    return add_buffer(enc, VAEncPackedHeaderDataBufferType,
                      data, (unsigned int)len, list, count, max_count);
}

static int add_packed_header(tr_vaapi_ctx_t *enc, VAEncPackedHeaderType hdr_type,
                             const uint8_t *data, size_t len,
                             VABufferID *list, int *count, int max_count) {
    return add_packed_header_bits(enc, hdr_type, data, len, (uint32_t)(len * 8U),
                                  list, count, max_count);
}

static int add_rate_control_buffers(tr_vaapi_ctx_t *enc, bool include_fps,
                                    VABufferID *list, int *count, int max_count) {
    if (enc->rc_mode == VA_RC_CBR || enc->rc_mode == VA_RC_VBR) {
        va_misc_rc_t rc;
        memset(&rc, 0, sizeof(rc));
        rc.type                                 = VAEncMiscParameterTypeRateControl;
        rc.param.bits_per_second                = enc->bitrate_bps;
        rc.param.target_percentage              = (enc->rc_mode == VA_RC_CBR) ? 100U : 90U;
        rc.param.window_size                    = 500U; /* 500 ms */
        rc.param.initial_qp                     = 26U;
        rc.param.min_qp                         = 16U;
        rc.param.max_qp                         = 48U;
        rc.param.rc_flags.bits.disable_frame_skip   = 1;
        rc.param.rc_flags.bits.disable_bit_stuffing = 1;

        if (add_buffer(enc, VAEncMiscParameterBufferType,
                       &rc, (unsigned int)sizeof(rc), list, count, max_count) != 0) {
            return -1;
        }

        uint32_t vbv = compute_vbv_bits(enc->bitrate_bps);
        va_misc_hrd_t hrd;
        memset(&hrd, 0, sizeof(hrd));
        hrd.type                          = VAEncMiscParameterTypeHRD;
        hrd.param.buffer_size             = vbv;
        hrd.param.initial_buffer_fullness = vbv;

        if (add_buffer(enc, VAEncMiscParameterBufferType,
                       &hrd, (unsigned int)sizeof(hrd), list, count, max_count) != 0) {
            return -1;
        }
    }

    if (include_fps) {
        va_misc_fps_t fps_param;
        memset(&fps_param, 0, sizeof(fps_param));
        fps_param.type            = VAEncMiscParameterTypeFrameRate;
        fps_param.param.framerate = enc->fps & 0xFFFFU;
        if (add_buffer(enc, VAEncMiscParameterBufferType,
                       &fps_param, (unsigned int)sizeof(fps_param), list, count, max_count) != 0) {
            return -1;
        }
    }
    return 0;
}

int tr_vaapi_build_h264_buffers(tr_vaapi_ctx_t *enc, bool is_idr,
                                VABufferID *bufs, int *nbufs, int max_bufs) {
    if (is_idr) {
        VAEncSequenceParameterBufferH264 seq;
        memset(&seq, 0, sizeof(seq));
        seq.seq_parameter_set_id   = 0;
        seq.level_idc              = enc->level_idc;
        seq.intra_period           = TR_VAAPI_GOP_LENGTH;
        seq.intra_idr_period       = TR_VAAPI_GOP_LENGTH;
        seq.ip_period              = 1; /* 0 B-frames */
        seq.bits_per_second        = enc->bitrate_bps;
        seq.max_num_ref_frames     = 1;
        seq.picture_width_in_mbs   = (uint16_t)(enc->aligned_w / 16U);
        seq.picture_height_in_mbs  = (uint16_t)(enc->aligned_h / 16U);

        seq.seq_fields.bits.chroma_format_idc                 = 1;
        seq.seq_fields.bits.frame_mbs_only_flag               = 1;
        seq.seq_fields.bits.direct_8x8_inference_flag         = 1;
        seq.seq_fields.bits.log2_max_frame_num_minus4         = 4;
        seq.seq_fields.bits.pic_order_cnt_type                = 0;
        seq.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 = 4;

        if (enc->aligned_w != enc->enc_w || enc->aligned_h != enc->enc_h) {
            seq.frame_cropping_flag      = 1;
            seq.frame_crop_right_offset  = (enc->aligned_w - enc->enc_w) / 2U;
            seq.frame_crop_bottom_offset = (enc->aligned_h - enc->enc_h) / 2U;
        }

        seq.vui_parameters_present_flag               = 1;
        seq.vui_fields.bits.timing_info_present_flag  = 1;
        seq.vui_fields.bits.fixed_frame_rate_flag     = 1;
        seq.vui_fields.bits.bitstream_restriction_flag = 1;
        seq.vui_fields.bits.motion_vectors_over_pic_boundaries_flag = 1;
        seq.vui_fields.bits.log2_max_mv_length_horizontal = 15;
        seq.vui_fields.bits.log2_max_mv_length_vertical   = 15;
        seq.num_units_in_tick                         = 1;
        seq.time_scale                                = enc->fps * 2U;

        if (add_buffer(enc, VAEncSequenceParameterBufferType,
                       &seq, (unsigned int)sizeof(seq), bufs, nbufs, max_bufs) != 0) {
            return -1;
        }
        if (add_rate_control_buffers(enc, true, bufs, nbufs, max_bufs) != 0) {
            return -1;
        }
    } else if (enc->bitrate_dirty) {
        if (add_rate_control_buffers(enc, false, bufs, nbufs, max_bufs) != 0) {
            return -1;
        }
    }

    /* Picture parameters */
    VAEncPictureParameterBufferH264 pic;
    memset(&pic, 0, sizeof(pic));
    pic.CurrPic.picture_id          = enc->recon_surfaces[enc->cur_recon_idx];
    pic.CurrPic.frame_idx           = enc->frame_num;
    pic.CurrPic.flags               = 0;
    pic.CurrPic.TopFieldOrderCnt    = enc->poc;
    pic.CurrPic.BottomFieldOrderCnt = enc->poc;

    for (int i = 0; i < 16; i++) {
        pic.ReferenceFrames[i].picture_id = VA_INVALID_SURFACE;
        pic.ReferenceFrames[i].flags      = VA_PICTURE_H264_INVALID;
    }
    if (!is_idr && enc->has_ref) {
        pic.ReferenceFrames[0].picture_id          = enc->recon_surfaces[enc->ref_recon_idx];
        pic.ReferenceFrames[0].frame_idx           = enc->prev_frame_num;
        pic.ReferenceFrames[0].flags               = VA_PICTURE_H264_SHORT_TERM_REFERENCE;
        pic.ReferenceFrames[0].TopFieldOrderCnt    = enc->prev_poc;
        pic.ReferenceFrames[0].BottomFieldOrderCnt = enc->prev_poc;
    }

    pic.coded_buf                      = enc->coded_buf;
    pic.pic_parameter_set_id           = 0;
    pic.seq_parameter_set_id           = 0;
    pic.frame_num                      = (uint16_t)enc->frame_num;
    pic.pic_init_qp                    = 26;
    pic.num_ref_idx_l0_active_minus1   = 0;
    pic.num_ref_idx_l1_active_minus1   = 0;

    pic.pic_fields.bits.idr_pic_flag                           = is_idr ? 1U : 0U;
    pic.pic_fields.bits.reference_pic_flag                     = 1U;
    pic.pic_fields.bits.entropy_coding_mode_flag               =
        (enc->va_profile != VAProfileH264ConstrainedBaseline) ? 1U : 0U;
    pic.pic_fields.bits.transform_8x8_mode_flag                =
        (enc->va_profile == VAProfileH264High) ? 1U : 0U;
    pic.pic_fields.bits.deblocking_filter_control_present_flag = 1U;

    if (add_buffer(enc, VAEncPictureParameterBufferType,
                   &pic, (unsigned int)sizeof(pic), bufs, nbufs, max_bufs) != 0) {
        return -1;
    }

    if (is_idr) {
        if (enc->packed_hdr_caps & VA_ENC_PACKED_HEADER_SEQUENCE) {
            uint8_t sps_nal[256];
            size_t sps_len = tr_vaapi_pack_h264_sps(enc, sps_nal, sizeof(sps_nal));
            if (add_packed_header(enc, VAEncPackedHeaderSequence,
                                  sps_nal, sps_len, bufs, nbufs, max_bufs) != 0) {
                return -1;
            }
        }
        if (enc->packed_hdr_caps & VA_ENC_PACKED_HEADER_PICTURE) {
            uint8_t pps_nal[128];
            size_t pps_len = tr_vaapi_pack_h264_pps(enc, pps_nal, sizeof(pps_nal));
            if (add_packed_header(enc, VAEncPackedHeaderPicture,
                                  pps_nal, pps_len, bufs, nbufs, max_bufs) != 0) {
                return -1;
            }
        }
    }

    /* Single slice covering entire frame */
    VAEncSliceParameterBufferH264 slice;
    memset(&slice, 0, sizeof(slice));
    slice.macroblock_address = 0;
    slice.num_macroblocks    = (enc->aligned_w / 16U) * (enc->aligned_h / 16U);
    slice.macroblock_info    = VA_INVALID_ID;
    slice.slice_type         = is_idr ? 2U : 0U; /* 2=I, 0=P */
    slice.pic_parameter_set_id = 0;
    slice.idr_pic_id         = enc->idr_pic_id;
    slice.pic_order_cnt_lsb  = (uint16_t)(enc->poc & 0xFF);

    for (int i = 0; i < 32; i++) {
        slice.RefPicList0[i].picture_id = VA_INVALID_SURFACE;
        slice.RefPicList0[i].flags      = VA_PICTURE_H264_INVALID;
        slice.RefPicList1[i].picture_id = VA_INVALID_SURFACE;
        slice.RefPicList1[i].flags      = VA_PICTURE_H264_INVALID;
    }
    if (!is_idr && enc->has_ref) {
        slice.RefPicList0[0] = pic.ReferenceFrames[0];
    }

    if (enc->packed_hdr_caps & VA_ENC_PACKED_HEADER_SLICE) {
        uint8_t slice_hdr[64];
        uint32_t slice_bits = 0;
        size_t slice_len = tr_vaapi_pack_h264_slice_hdr(enc, is_idr, slice_hdr, sizeof(slice_hdr), &slice_bits);
        if (add_packed_header_bits(enc, VAEncPackedHeaderSlice,
                                   slice_hdr, slice_len, slice_bits, bufs, nbufs, max_bufs) != 0) {
            return -1;
        }
    }

    return add_buffer(enc, VAEncSliceParameterBufferType,
                      &slice, (unsigned int)sizeof(slice), bufs, nbufs, max_bufs);
}

_Static_assert(sizeof(VAConfigAttribValEncHEVCBlockSizes) == sizeof(uint32_t),
               "VAConfigAttribValEncHEVCBlockSizes must be 32 bits");

static uint8_t clamp_hevc_tf_depth(uint8_t min_d, uint8_t max_d, uint8_t max_allowed) {
    if (min_d > max_d) {
        return (2U <= max_allowed) ? 2U : max_allowed;
    }
    uint8_t hi = (max_d <= max_allowed) ? max_d : max_allowed;
    uint8_t lo = (min_d <= hi) ? min_d : hi;
    uint8_t d  = 2U;
    if (d > hi) {
        d = hi;
    }
    if (d < lo) {
        d = lo;
    }
    return d;
}

static void set_default_hevc_geom(VAEntrypoint entrypoint, const char *vendor,
                                  tr_vaapi_hevc_geom_t *out) {
    out->log2_min_luma_cb_size_minus3        = 0U; /* 8x8 min CB */
    out->log2_diff_max_min_luma_cb_size      = 3U; /* 64x64 CTU */
    out->log2_min_luma_tb_size_minus2        = 0U; /* 4x4 min TB */
    out->log2_diff_max_min_luma_tb_size      = 3U; /* 32x32 max TB */
    out->max_transform_hierarchy_depth_inter = 2U;
    out->max_transform_hierarchy_depth_intra = 2U;
    out->diff_cu_qp_delta_depth              = 3U;
    out->ctu_log2                            = 6U;
    out->ctu_size                            = 64U;
    out->min_cb_size                         = 8U;

    if (entrypoint == VAEntrypointEncSlice && vendor && strcasestr(vendor, "intel") != NULL) {
        out->log2_diff_max_min_luma_cb_size = 2U; /* 32x32 CTU */
        out->diff_cu_qp_delta_depth         = 2U;
        out->ctu_log2                       = 5U;
        out->ctu_size                       = 32U;
    }
}

void tr_vaapi_hevc_select_geom(uint32_t block_sizes_attr, VAEntrypoint entrypoint,
                               const char *vendor, tr_vaapi_hevc_geom_t *out) {
    if (!out) {
        return;
    }
    if (block_sizes_attr == VA_ATTRIB_NOT_SUPPORTED || block_sizes_attr == 0U) {
        set_default_hevc_geom(entrypoint, vendor, out);
        return;
    }

    VAConfigAttribValEncHEVCBlockSizes bs;
    bs.value = block_sizes_attr;

    uint8_t ctb_log2        = (uint8_t)(bs.bits.log2_max_coding_tree_block_size_minus3 + 3U);
    uint8_t drv_min_ctb     = (uint8_t)(bs.bits.log2_min_coding_tree_block_size_minus3 + 3U);
    uint8_t drv_min_cb_log2 = (uint8_t)(bs.bits.log2_min_luma_coding_block_size_minus3 + 3U);
    uint8_t drv_max_tb_log2 = (uint8_t)(bs.bits.log2_max_luma_transform_block_size_minus2 + 2U);
    uint8_t min_tb_log2     = (uint8_t)(bs.bits.log2_min_luma_transform_block_size_minus2 + 2U);

    if (ctb_log2 < 4U || ctb_log2 < drv_min_ctb ||
        drv_min_cb_log2 > ctb_log2 || min_tb_log2 >= ctb_log2 ||
        drv_max_tb_log2 < min_tb_log2) {
        set_default_hevc_geom(entrypoint, vendor, out);
        return;
    }

    /* Preserve driver's minimum TB lower bound; raise min CB if needed (H.265 7.4.3.2.1). */
    uint8_t min_cb_log2 = (drv_min_cb_log2 > (uint8_t)(min_tb_log2 + 1U))
        ? drv_min_cb_log2
        : (uint8_t)(min_tb_log2 + 1U);

    uint8_t tb_cap = (ctb_log2 < 5U) ? ctb_log2 : 5U;
    uint8_t max_tb_log2 = (drv_max_tb_log2 < tb_cap) ? drv_max_tb_log2 : tb_cap;

    uint8_t depth_cap = (uint8_t)(ctb_log2 - min_tb_log2);
    out->log2_min_luma_cb_size_minus3   = (uint8_t)(min_cb_log2 - 3U);
    out->log2_diff_max_min_luma_cb_size = (uint8_t)(ctb_log2 - min_cb_log2);
    out->log2_min_luma_tb_size_minus2   = (uint8_t)(min_tb_log2 - 2U);
    out->log2_diff_max_min_luma_tb_size = (uint8_t)(max_tb_log2 - min_tb_log2);
    out->max_transform_hierarchy_depth_inter = clamp_hevc_tf_depth(
        (uint8_t)bs.bits.min_max_transform_hierarchy_depth_inter,
        (uint8_t)bs.bits.max_max_transform_hierarchy_depth_inter,
        depth_cap);
    out->max_transform_hierarchy_depth_intra = clamp_hevc_tf_depth(
        (uint8_t)bs.bits.min_max_transform_hierarchy_depth_intra,
        (uint8_t)bs.bits.max_max_transform_hierarchy_depth_intra,
        depth_cap);
    out->diff_cu_qp_delta_depth = out->log2_diff_max_min_luma_cb_size;
    out->ctu_log2               = ctb_log2;
    out->ctu_size               = 1U << ctb_log2;
    out->min_cb_size            = 1U << min_cb_log2;
}

bool tr_vaapi_hevc_select_amp(uint32_t features_attr) {
    if (features_attr == VA_ATTRIB_NOT_SUPPORTED) {
        return false;
    }
    VAConfigAttribValEncHEVCFeatures feat;
    feat.value = features_attr;
    return feat.bits.amp == VA_FEATURE_REQUIRED;
}

int tr_vaapi_build_hevc_buffers(tr_vaapi_ctx_t *enc, bool is_idr,
                                VABufferID *bufs, int *nbufs, int max_bufs) {
    tr_vaapi_hevc_geom_t geom = enc->hevc_geom;
    if (geom.ctu_size == 0U) {
        const char *vendor = (enc->dpy && enc->libs.vaQueryVendorString)
            ? enc->libs.vaQueryVendorString(enc->dpy)
            : NULL;
        tr_vaapi_hevc_select_geom(VA_ATTRIB_NOT_SUPPORTED, enc->va_entrypoint, vendor, &geom);
        enc->hevc_geom = geom;
    }
    if (is_idr) {
        VAEncSequenceParameterBufferHEVC seq;
        memset(&seq, 0, sizeof(seq));
        seq.general_profile_idc       = 1; /* Main */
        seq.general_level_idc         = enc->level_idc;
        seq.general_tier_flag         = 0;
        seq.intra_period              = TR_VAAPI_GOP_LENGTH;
        seq.intra_idr_period          = TR_VAAPI_GOP_LENGTH;
        seq.ip_period                 = 1; /* 0 B-frames */
        seq.bits_per_second           = enc->bitrate_bps;
        seq.pic_width_in_luma_samples  = (uint16_t)enc->aligned_w;
        seq.pic_height_in_luma_samples = (uint16_t)enc->aligned_h;

        seq.seq_fields.bits.chroma_format_idc = 1;
        seq.seq_fields.bits.amp_enabled_flag  = enc->hevc_amp_enabled ? 1U : 0U;
        seq.seq_fields.bits.low_delay_seq     = 1;

        seq.log2_min_luma_coding_block_size_minus3   = geom.log2_min_luma_cb_size_minus3;
        seq.log2_diff_max_min_luma_coding_block_size = geom.log2_diff_max_min_luma_cb_size;
        seq.log2_min_transform_block_size_minus2     = geom.log2_min_luma_tb_size_minus2;
        seq.log2_diff_max_min_transform_block_size   = geom.log2_diff_max_min_luma_tb_size;
        seq.max_transform_hierarchy_depth_inter      = geom.max_transform_hierarchy_depth_inter;
        seq.max_transform_hierarchy_depth_intra      = geom.max_transform_hierarchy_depth_intra;

        seq.vui_parameters_present_flag             = 1;
        seq.vui_fields.bits.vui_timing_info_present_flag = 1;
        seq.vui_num_units_in_tick                   = 1;
        seq.vui_time_scale                          = enc->fps;

        if (add_buffer(enc, VAEncSequenceParameterBufferType,
                       &seq, (unsigned int)sizeof(seq), bufs, nbufs, max_bufs) != 0) {
            return -1;
        }
        if (add_rate_control_buffers(enc, true, bufs, nbufs, max_bufs) != 0) {
            return -1;
        }
    } else if (enc->bitrate_dirty) {
        if (add_rate_control_buffers(enc, false, bufs, nbufs, max_bufs) != 0) {
            return -1;
        }
    }

    /* Picture parameters */
    VAEncPictureParameterBufferHEVC pic;
    memset(&pic, 0, sizeof(pic));
    pic.decoded_curr_pic.picture_id    = enc->recon_surfaces[enc->cur_recon_idx];
    pic.decoded_curr_pic.pic_order_cnt = enc->poc;
    pic.decoded_curr_pic.flags         = 0;

    for (int i = 0; i < 15; i++) {
        pic.reference_frames[i].picture_id = VA_INVALID_SURFACE;
        pic.reference_frames[i].flags      = VA_PICTURE_HEVC_INVALID;
    }
    if (!is_idr && enc->has_ref) {
        pic.reference_frames[0].picture_id    = enc->recon_surfaces[enc->ref_recon_idx];
        pic.reference_frames[0].pic_order_cnt = enc->prev_poc;
        pic.reference_frames[0].flags         = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
    }

    pic.coded_buf                              = enc->coded_buf;
    pic.collocated_ref_pic_index               = 0xFF;
    pic.pic_init_qp                            = 26;
    pic.diff_cu_qp_delta_depth                 = geom.diff_cu_qp_delta_depth;
    pic.num_ref_idx_l0_default_active_minus1   = 0;
    pic.num_ref_idx_l1_default_active_minus1   = 0;
    pic.slice_pic_parameter_set_id             = 0;
    pic.nal_unit_type                          = is_idr ? 19U : 1U; /* IDR_W_RADL / TRAIL_R */

    pic.pic_fields.bits.idr_pic_flag                           = is_idr ? 1U : 0U;
    pic.pic_fields.bits.coding_type                            = is_idr ? 1U : 2U; /* 1=I, 2=P */
    pic.pic_fields.bits.reference_pic_flag                     = 1U;
    pic.pic_fields.bits.cu_qp_delta_enabled_flag               = 1U;
    pic.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag = 1U;

    if (add_buffer(enc, VAEncPictureParameterBufferType,
                   &pic, (unsigned int)sizeof(pic), bufs, nbufs, max_bufs) != 0) {
        return -1;
    }

    if (is_idr) {
        if (enc->packed_hdr_caps & VA_ENC_PACKED_HEADER_SEQUENCE) {
            uint8_t seq_nals[384];
            size_t vps_len = tr_vaapi_pack_hevc_vps(enc, seq_nals, sizeof(seq_nals));
            size_t sps_len = (vps_len > 0)
                ? tr_vaapi_pack_hevc_sps(enc, seq_nals + vps_len, sizeof(seq_nals) - vps_len)
                : 0;
            if (vps_len == 0 || sps_len == 0 ||
                add_packed_header(enc, VAEncPackedHeaderSequence,
                                  seq_nals, vps_len + sps_len, bufs, nbufs, max_bufs) != 0) {
                return -1;
            }
        }
        if (enc->packed_hdr_caps & VA_ENC_PACKED_HEADER_PICTURE) {
            uint8_t pps_nal[128];
            size_t pps_len = tr_vaapi_pack_hevc_pps(enc, pps_nal, sizeof(pps_nal));
            if (add_packed_header(enc, VAEncPackedHeaderPicture,
                                  pps_nal, pps_len, bufs, nbufs, max_bufs) != 0) {
                return -1;
            }
        }
    }

    /* Single slice covering entire frame */
    const bool use_gpb = (enc->va_entrypoint == VAEntrypointEncSliceLP);
    VAEncSliceParameterBufferHEVC slice;
    memset(&slice, 0, sizeof(slice));
    slice.slice_segment_address      = 0;
    slice.num_ctu_in_slice           = ((enc->aligned_w + geom.ctu_size - 1U) >> geom.ctu_log2) *
                                       ((enc->aligned_h + geom.ctu_size - 1U) >> geom.ctu_log2);
    slice.slice_type                 = is_idr ? 2U : (use_gpb ? 0U : 1U);
    slice.slice_pic_parameter_set_id = 0;
    slice.max_num_merge_cand         = 5;
    slice.slice_fields.bits.last_slice_of_pic_flag = 1U;
    slice.slice_fields.bits.slice_loop_filter_across_slices_enabled_flag = 1U;

    for (int i = 0; i < 15; i++) {
        slice.ref_pic_list0[i].picture_id = VA_INVALID_SURFACE;
        slice.ref_pic_list0[i].flags      = VA_PICTURE_HEVC_INVALID;
        slice.ref_pic_list1[i].picture_id = VA_INVALID_SURFACE;
        slice.ref_pic_list1[i].flags      = VA_PICTURE_HEVC_INVALID;
    }
    if (!is_idr && enc->has_ref) {
        slice.ref_pic_list0[0] = pic.reference_frames[0];
        if (use_gpb) {
            slice.ref_pic_list1[0] = pic.reference_frames[0];
        }
    }

    if (enc->packed_hdr_caps & VA_ENC_PACKED_HEADER_SLICE) {
        uint8_t slice_hdr[64];
        uint32_t slice_bits = 0;
        size_t slice_len = tr_vaapi_pack_hevc_slice_hdr(enc, is_idr, slice_hdr, sizeof(slice_hdr), &slice_bits);
        if (add_packed_header_bits(enc, VAEncPackedHeaderSlice,
                                   slice_hdr, slice_len, slice_bits, bufs, nbufs, max_bufs) != 0) {
            return -1;
        }
    }

    return add_buffer(enc, VAEncSliceParameterBufferType,
                      &slice, (unsigned int)sizeof(slice), bufs, nbufs, max_bufs);
}
