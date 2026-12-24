#include "tr_vaapi_internal.h"

#include <string.h>

typedef struct {
    uint8_t buf[256];
    size_t  bit_pos;
} tr_bs_t;

static void bs_init(tr_bs_t *bs) {
    memset(bs->buf, 0, sizeof(bs->buf));
    bs->bit_pos = 0;
}

static void bs_put_bits(tr_bs_t *bs, uint32_t val, int nbits) {
    for (int i = nbits - 1; i >= 0; i--) {
        size_t byte_idx = bs->bit_pos >> 3;
        if (byte_idx >= sizeof(bs->buf)) {
            return;
        }
        if ((val >> i) & 1U) {
            bs->buf[byte_idx] |= (uint8_t)(1U << (7U - (bs->bit_pos & 7U)));
        }
        bs->bit_pos++;
    }
}

static void bs_put_ue(tr_bs_t *bs, uint32_t val) {
    uint32_t v = val + 1U;
    int bits = 0;
    for (uint32_t t = v; t > 1U; t >>= 1) {
        bits++;
    }
    bs_put_bits(bs, 0, bits);
    bs_put_bits(bs, v, bits + 1);
}

static void bs_put_se(tr_bs_t *bs, int32_t val) {
    uint32_t mapped = (val <= 0) ? (uint32_t)(-2 * val) : (uint32_t)(2 * val - 1);
    bs_put_ue(bs, mapped);
}

static void bs_rbsp_trailing(tr_bs_t *bs) {
    bs_put_bits(bs, 1, 1);
    while (bs->bit_pos & 7U) {
        bs_put_bits(bs, 0, 1);
    }
}

/* Convert RBSP bytes to Annex-B NAL with 00 00 03 emulation prevention */
static size_t bs_to_annexb(const tr_bs_t *bs, const uint8_t *nal_hdr, size_t nal_hdr_len,
                           uint8_t *out, size_t out_cap) {
    size_t rbsp_len = (bs->bit_pos + 7U) >> 3;
    if (out_cap < 4U + nal_hdr_len + rbsp_len * 2U) {
        return 0;
    }
    size_t pos = 0;
    out[pos++] = 0x00;
    out[pos++] = 0x00;
    out[pos++] = 0x00;
    out[pos++] = 0x01;
    for (size_t i = 0; i < nal_hdr_len; i++) {
        out[pos++] = nal_hdr[i];
    }

    int zeros = 0;
    for (size_t i = 0; i < rbsp_len; i++) {
        uint8_t b = bs->buf[i];
        if (zeros == 2 && b <= 0x03U) {
            out[pos++] = 0x03;
            zeros = 0;
        }
        out[pos++] = b;
        zeros = (b == 0x00U) ? (zeros + 1) : 0;
    }
    return pos;
}

static size_t pack_slice_annexb(const tr_bs_t *bs, const uint8_t *nal_hdr, size_t hdr_len,
                                uint8_t *out, size_t out_cap, uint32_t *out_bits) {
    size_t nbytes = (bs->bit_pos + 7U) / 8U;
    if (4U + hdr_len + nbytes > out_cap) {
        return 0;
    }
    out[0] = 0x00;
    out[1] = 0x00;
    out[2] = 0x00;
    out[3] = 0x01;
    memcpy(out + 4U, nal_hdr, hdr_len);

    size_t pos = 4U + hdr_len;
    uint32_t epb_count = 0;
    int zeros = 0;
    for (size_t i = 0; i < nbytes; i++) {
        uint8_t b = bs->buf[i];
        if (zeros == 2 && b <= 0x03U) {
            if (pos + 1U >= out_cap) {
                return 0;
            }
            out[pos++] = 0x03U;
            epb_count++;
            zeros = 0;
        }
        if (pos >= out_cap) {
            return 0;
        }
        out[pos++] = b;
        zeros = (b == 0x00U) ? (zeros + 1) : 0;
    }
    if (out_bits) {
        *out_bits = (uint32_t)((4U + hdr_len) * 8U + bs->bit_pos + epb_count * 8U);
    }
    return pos;
}

size_t tr_vaapi_pack_h264_sps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap) {
    tr_bs_t bs;
    bs_init(&bs);

    uint8_t profile_idc = 100;
    if (enc->va_profile == VAProfileH264ConstrainedBaseline) {
        profile_idc = 66;
    } else if (enc->va_profile == VAProfileH264Main) {
        profile_idc = 77;
    }

    bs_put_bits(&bs, profile_idc, 8);
    bs_put_bits(&bs, profile_idc == 66 ? 1U : 0U, 1); /* constraint_set0_flag */
    bs_put_bits(&bs, profile_idc == 66 ? 1U : 0U, 1); /* constraint_set1_flag */
    bs_put_bits(&bs, 0, 1);                           /* constraint_set2_flag */
    bs_put_bits(&bs, 0, 1);                           /* constraint_set3_flag */
    bs_put_bits(&bs, 0, 1);                           /* constraint_set4_flag */
    bs_put_bits(&bs, 0, 1);                           /* constraint_set5_flag */
    bs_put_bits(&bs, 0, 2);                           /* reserved_zero_2bits */
    bs_put_bits(&bs, enc->level_idc, 8);
    bs_put_ue(&bs, 0); /* seq_parameter_set_id */

    if (profile_idc == 100) {
        bs_put_ue(&bs, 1); /* chroma_format_idc = 4:2:0 */
        bs_put_ue(&bs, 0); /* bit_depth_luma_minus8 */
        bs_put_ue(&bs, 0); /* bit_depth_chroma_minus8 */
        bs_put_bits(&bs, 0, 1); /* qpprime_y_zero_transform_bypass_flag */
        bs_put_bits(&bs, 0, 1); /* seq_scaling_matrix_present_flag */
    }

    bs_put_ue(&bs, 4); /* log2_max_frame_num_minus4 -> max 256 */
    bs_put_ue(&bs, 0); /* pic_order_cnt_type = 0 */
    bs_put_ue(&bs, 4); /* log2_max_pic_order_cnt_lsb_minus4 -> max 256 */
    bs_put_ue(&bs, 1); /* max_num_ref_frames */
    bs_put_bits(&bs, 0, 1); /* gaps_in_frame_num_value_allowed_flag */
    bs_put_ue(&bs, (enc->aligned_w / 16U) - 1U);
    bs_put_ue(&bs, (enc->aligned_h / 16U) - 1U);
    bs_put_bits(&bs, 1, 1); /* frame_mbs_only_flag */
    bs_put_bits(&bs, 1, 1); /* direct_8x8_inference_flag */

    bool crop = (enc->aligned_w != enc->enc_w) || (enc->aligned_h != enc->enc_h);
    bs_put_bits(&bs, crop ? 1U : 0U, 1);
    if (crop) {
        bs_put_ue(&bs, 0);
        bs_put_ue(&bs, (enc->aligned_w - enc->enc_w) / 2U);
        bs_put_ue(&bs, 0);
        bs_put_ue(&bs, (enc->aligned_h - enc->enc_h) / 2U);
    }

    /* VUI parameters: sRGB / BT.709 limited range + low-delay bitstream restriction */
    bs_put_bits(&bs, 1, 1); /* vui_parameters_present_flag */
    bs_put_bits(&bs, 0, 1); /* aspect_ratio_info_present_flag */
    bs_put_bits(&bs, 0, 1); /* overscan_info_present_flag */
    bs_put_bits(&bs, 1, 1); /* video_signal_type_present_flag */
    bs_put_bits(&bs, 5, 3); /* video_format = unspecified */
    bs_put_bits(&bs, 0, 1); /* video_full_range_flag = 0 (limited) */
    bs_put_bits(&bs, 1, 1); /* colour_description_present_flag */
    bs_put_bits(&bs, 1, 8); /* colour_primaries = BT.709 */
    bs_put_bits(&bs, 13, 8); /* transfer_characteristics = sRGB */
    bs_put_bits(&bs, 1, 8); /* matrix_coefficients = BT.709 */
    bs_put_bits(&bs, 0, 1); /* chroma_loc_info_present_flag */
    bs_put_bits(&bs, 1, 1); /* timing_info_present_flag */
    bs_put_bits(&bs, 1, 32); /* num_units_in_tick */
    bs_put_bits(&bs, enc->fps * 2U, 32); /* time_scale */
    bs_put_bits(&bs, 1, 1); /* fixed_frame_rate_flag */
    bs_put_bits(&bs, 0, 1); /* nal_hrd_parameters_present_flag */
    bs_put_bits(&bs, 0, 1); /* vcl_hrd_parameters_present_flag */
    bs_put_bits(&bs, 0, 1); /* pic_struct_present_flag */
    bs_put_bits(&bs, 1, 1); /* bitstream_restriction_flag */
    bs_put_bits(&bs, 1, 1); /* motion_vectors_over_pic_boundaries_flag */
    bs_put_ue(&bs, 0);      /* max_bytes_per_pic_denom */
    bs_put_ue(&bs, 0);      /* max_bits_per_mb_denom */
    bs_put_ue(&bs, 15);     /* log2_max_mv_length_horizontal */
    bs_put_ue(&bs, 15);     /* log2_max_mv_length_vertical */
    bs_put_ue(&bs, 0);      /* max_num_reorder_frames = 0 */
    bs_put_ue(&bs, 1);      /* max_dec_frame_buffering = 1 */

    bs_rbsp_trailing(&bs);
    const uint8_t hdr[1] = { 0x67 };
    return bs_to_annexb(&bs, hdr, 1, out, out_cap);
}

size_t tr_vaapi_pack_h264_pps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap) {
    tr_bs_t bs;
    bs_init(&bs);

    bool cabac = (enc->va_profile != VAProfileH264ConstrainedBaseline);
    bool high  = (enc->va_profile == VAProfileH264High);

    bs_put_ue(&bs, 0); /* pic_parameter_set_id */
    bs_put_ue(&bs, 0); /* seq_parameter_set_id */
    bs_put_bits(&bs, cabac ? 1U : 0U, 1); /* entropy_coding_mode_flag */
    bs_put_bits(&bs, 0, 1); /* bottom_field_pic_order_in_frame_present_flag */
    bs_put_ue(&bs, 0); /* num_slice_groups_minus1 */
    bs_put_ue(&bs, 0); /* num_ref_idx_l0_default_active_minus1 */
    bs_put_ue(&bs, 0); /* num_ref_idx_l1_default_active_minus1 */
    bs_put_bits(&bs, 0, 1); /* weighted_pred_flag */
    bs_put_bits(&bs, 0, 2); /* weighted_bipred_idc */
    bs_put_se(&bs, 0); /* pic_init_qp_minus26 */
    bs_put_se(&bs, 0); /* pic_init_qs_minus26 */
    bs_put_se(&bs, 0); /* chroma_qp_index_offset */
    bs_put_bits(&bs, 1, 1); /* deblocking_filter_control_present_flag */
    bs_put_bits(&bs, 0, 1); /* constrained_intra_pred_flag */
    bs_put_bits(&bs, 0, 1); /* redundant_pic_cnt_present_flag */

    if (high) {
        bs_put_bits(&bs, 1, 1); /* transform_8x8_mode_flag */
        bs_put_bits(&bs, 0, 1); /* pic_scaling_matrix_present_flag */
        bs_put_se(&bs, 0);      /* second_chroma_qp_index_offset */
    }

    bs_rbsp_trailing(&bs);
    const uint8_t hdr[1] = { 0x68 };
    return bs_to_annexb(&bs, hdr, 1, out, out_cap);
}

size_t tr_vaapi_pack_h264_slice_hdr(const tr_vaapi_ctx_t *enc, bool is_idr,
                                    uint8_t *out, size_t out_cap, uint32_t *out_bits) {
    tr_bs_t bs;
    bs_init(&bs);

    bs_put_ue(&bs, 0);
    bs_put_ue(&bs, is_idr ? 7U : 5U);
    bs_put_ue(&bs, 0);
    bs_put_bits(&bs, enc->frame_num, 8);
    if (is_idr) {
        bs_put_ue(&bs, enc->idr_pic_id);
    }
    bs_put_bits(&bs, (uint32_t)(enc->poc & 0xFF), 8);
    if (!is_idr) {
        bs_put_bits(&bs, 0, 1);
        bs_put_bits(&bs, 0, 1);
    }
    if (is_idr) {
        bs_put_bits(&bs, 0, 1);
        bs_put_bits(&bs, 0, 1);
    } else {
        bs_put_bits(&bs, 0, 1);
    }
    if (!is_idr && enc->va_profile != VAProfileH264ConstrainedBaseline) {
        bs_put_ue(&bs, 0);
    }
    bs_put_se(&bs, 0);
    bs_put_ue(&bs, 0);
    bs_put_se(&bs, 0);
    bs_put_se(&bs, 0);

    const uint8_t hdr[1] = { is_idr ? 0x65U : 0x41U };
    return pack_slice_annexb(&bs, hdr, 1, out, out_cap, out_bits);
}

static void bs_put_hevc_ptl(tr_bs_t *bs, uint8_t level_idc) {
    bs_put_bits(bs, 0, 2); /* general_profile_space */
    bs_put_bits(bs, 0, 1); /* general_tier_flag = Main */
    bs_put_bits(bs, 1, 5); /* general_profile_idc = Main */
    bs_put_bits(bs, 1U << 30, 32); /* general_profile_compatibility_flag[1] */
    bs_put_bits(bs, 1, 1); /* general_progressive_source_flag */
    bs_put_bits(bs, 0, 1); /* general_interlaced_source_flag */
    bs_put_bits(bs, 1, 1); /* general_non_packed_constraint_flag */
    bs_put_bits(bs, 1, 1); /* general_frame_only_constraint_flag */
    bs_put_bits(bs, 0, 12); /* general_reserved_zero_44bits (hi 12) */
    bs_put_bits(bs, 0, 32); /* general_reserved_zero_44bits (lo 32) */
    bs_put_bits(bs, level_idc, 8);
}

size_t tr_vaapi_pack_hevc_vps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap) {
    tr_bs_t bs;
    bs_init(&bs);

    bs_put_bits(&bs, 0, 4);      /* vps_video_parameter_set_id */
    bs_put_bits(&bs, 1, 1);      /* vps_base_layer_internal_flag */
    bs_put_bits(&bs, 1, 1);      /* vps_base_layer_available_flag */
    bs_put_bits(&bs, 0, 6);      /* vps_max_layers_minus1 */
    bs_put_bits(&bs, 0, 3);      /* vps_max_sub_layers_minus1 */
    bs_put_bits(&bs, 1, 1);      /* vps_temporal_id_nesting_flag */
    bs_put_bits(&bs, 0xFFFFU, 16); /* vps_reserved_0xffff_16bits */
    bs_put_hevc_ptl(&bs, enc->level_idc);
    bs_put_bits(&bs, 0, 1);      /* vps_sub_layer_ordering_info_present_flag */
    bs_put_ue(&bs, 1);           /* vps_max_dec_pic_buffering_minus1[0] */
    bs_put_ue(&bs, 0);           /* vps_max_num_reorder_pics[0] */
    bs_put_ue(&bs, 0);           /* vps_max_latency_increase_plus1[0] */
    bs_put_bits(&bs, 0, 6);      /* vps_max_layer_id */
    bs_put_ue(&bs, 0);           /* vps_num_layer_sets_minus1 */
    bs_put_bits(&bs, 0, 1);      /* vps_timing_info_present_flag */
    bs_put_bits(&bs, 0, 1);      /* vps_extension_flag */

    bs_rbsp_trailing(&bs);
    const uint8_t hdr[2] = { (uint8_t)(32U << 1), 0x01 };
    return bs_to_annexb(&bs, hdr, 2, out, out_cap);
}

size_t tr_vaapi_pack_hevc_sps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap) {
    tr_bs_t bs;
    bs_init(&bs);

    bs_put_bits(&bs, 0, 4); /* sps_video_parameter_set_id */
    bs_put_bits(&bs, 0, 3); /* sps_max_sub_layers_minus1 */
    bs_put_bits(&bs, 1, 1); /* sps_temporal_id_nesting_flag */
    bs_put_hevc_ptl(&bs, enc->level_idc);
    bs_put_ue(&bs, 0); /* sps_seq_parameter_set_id */
    bs_put_ue(&bs, 1); /* chroma_format_idc = 4:2:0 */
    uint32_t coded_w = enc->aligned_w;
    uint32_t coded_h = enc->aligned_h;
    bs_put_ue(&bs, coded_w);
    bs_put_ue(&bs, coded_h);

    bool crop = (coded_w != enc->enc_w) || (coded_h != enc->enc_h);
    bs_put_bits(&bs, crop ? 1U : 0U, 1); /* conformance_window_flag */
    if (crop) {
        bs_put_ue(&bs, 0);
        bs_put_ue(&bs, (coded_w - enc->enc_w) / 2U);
        bs_put_ue(&bs, 0);
        bs_put_ue(&bs, (coded_h - enc->enc_h) / 2U);
    }

    bs_put_ue(&bs, 0); /* bit_depth_luma_minus8 */
    bs_put_ue(&bs, 0); /* bit_depth_chroma_minus8 */
    bs_put_ue(&bs, 4); /* log2_max_pic_order_cnt_lsb_minus4 */
    bs_put_bits(&bs, 0, 1); /* sps_sub_layer_ordering_info_present_flag */
    bs_put_ue(&bs, 1); /* sps_max_dec_pic_buffering_minus1[0] */
    bs_put_ue(&bs, 0); /* sps_max_num_reorder_pics[0] */
    bs_put_ue(&bs, 0); /* sps_max_latency_increase_plus1[0] */
    bs_put_ue(&bs, enc->hevc_geom.log2_min_luma_cb_size_minus3);
    bs_put_ue(&bs, enc->hevc_geom.log2_diff_max_min_luma_cb_size);
    bs_put_ue(&bs, enc->hevc_geom.log2_min_luma_tb_size_minus2);
    bs_put_ue(&bs, enc->hevc_geom.log2_diff_max_min_luma_tb_size);
    bs_put_ue(&bs, enc->hevc_geom.max_transform_hierarchy_depth_inter);
    bs_put_ue(&bs, enc->hevc_geom.max_transform_hierarchy_depth_intra);
    bs_put_bits(&bs, 0, 1); /* scaling_list_enabled_flag */
    bs_put_bits(&bs, enc->hevc_amp_enabled ? 1U : 0U, 1); /* amp_enabled_flag */
    bs_put_bits(&bs, 0, 1); /* sample_adaptive_offset_enabled_flag */
    bs_put_bits(&bs, 0, 1); /* pcm_enabled_flag */

    /* Single short-term RPS: 1 negative reference at delta_poc = -1 */
    bs_put_ue(&bs, 1);      /* num_short_term_ref_pic_sets */
    bs_put_ue(&bs, 1);      /* num_negative_pics */
    bs_put_ue(&bs, 0);      /* num_positive_pics */
    bs_put_ue(&bs, 0);      /* delta_poc_s0_minus1[0] */
    bs_put_bits(&bs, 1, 1); /* used_by_curr_pic_s0_flag[0] */

    bs_put_bits(&bs, 0, 1); /* long_term_ref_pics_present_flag */
    bs_put_bits(&bs, 0, 1); /* sps_temporal_mvp_enabled_flag */
    bs_put_bits(&bs, 0, 1); /* strong_intra_smoothing_enabled_flag */

    /* VUI parameters: sRGB / BT.709 limited range + timing info */
    bs_put_bits(&bs, 1, 1); /* vui_parameters_present_flag */
    bs_put_bits(&bs, 0, 1); /* aspect_ratio_info_present_flag */
    bs_put_bits(&bs, 0, 1); /* overscan_info_present_flag */
    bs_put_bits(&bs, 1, 1); /* video_signal_type_present_flag */
    bs_put_bits(&bs, 5, 3); /* video_format = unspecified */
    bs_put_bits(&bs, 0, 1); /* video_full_range_flag = 0 (limited) */
    bs_put_bits(&bs, 1, 1); /* colour_description_present_flag */
    bs_put_bits(&bs, 1, 8); /* colour_primaries = BT.709 */
    bs_put_bits(&bs, 13, 8); /* transfer_characteristics = sRGB */
    bs_put_bits(&bs, 1, 8); /* matrix_coefficients = BT.709 */
    bs_put_bits(&bs, 0, 1); /* chroma_loc_info_present_flag */
    bs_put_bits(&bs, 0, 1); /* neutral_chroma_indication_flag */
    bs_put_bits(&bs, 0, 1); /* field_seq_flag */
    bs_put_bits(&bs, 0, 1); /* frame_field_info_present_flag */
    bs_put_bits(&bs, 0, 1); /* default_display_window_flag */
    bs_put_bits(&bs, 1, 1); /* vui_timing_info_present_flag */
    bs_put_bits(&bs, 1, 32); /* vui_num_units_in_tick */
    bs_put_bits(&bs, enc->fps, 32); /* vui_time_scale */
    bs_put_bits(&bs, 0, 1); /* vui_poc_proportional_to_timing_flag */
    bs_put_bits(&bs, 0, 1); /* vui_hrd_parameters_present_flag */
    bs_put_bits(&bs, 0, 1); /* bitstream_restriction_flag */

    bs_put_bits(&bs, 0, 1); /* sps_extension_present_flag */

    bs_rbsp_trailing(&bs);
    const uint8_t hdr[2] = { (uint8_t)(33U << 1), 0x01 };
    return bs_to_annexb(&bs, hdr, 2, out, out_cap);
}

size_t tr_vaapi_pack_hevc_pps(const tr_vaapi_ctx_t *enc, uint8_t *out, size_t out_cap) {
    tr_bs_t bs;
    bs_init(&bs);

    bs_put_ue(&bs, 0); /* pps_pic_parameter_set_id */
    bs_put_ue(&bs, 0); /* pps_seq_parameter_set_id */
    bs_put_bits(&bs, 0, 1); /* dependent_slice_segments_enabled_flag */
    bs_put_bits(&bs, 0, 1); /* output_flag_present_flag */
    bs_put_bits(&bs, 0, 3); /* num_extra_slice_header_bits */
    bs_put_bits(&bs, 0, 1); /* sign_data_hiding_enabled_flag */
    bs_put_bits(&bs, 0, 1); /* cabac_init_present_flag */
    bs_put_ue(&bs, 0); /* num_ref_idx_l0_default_active_minus1 */
    bs_put_ue(&bs, 0); /* num_ref_idx_l1_default_active_minus1 */
    bs_put_se(&bs, 0); /* init_qp_minus26 */
    bs_put_bits(&bs, 0, 1); /* constrained_intra_pred_flag */
    bs_put_bits(&bs, 0, 1); /* transform_skip_enabled_flag */
    bs_put_bits(&bs, 1, 1); /* cu_qp_delta_enabled_flag */
    bs_put_ue(&bs, enc->hevc_geom.diff_cu_qp_delta_depth); /* diff_cu_qp_delta_depth */
    bs_put_se(&bs, 0); /* pps_cb_qp_offset */
    bs_put_se(&bs, 0); /* pps_cr_qp_offset */
    bs_put_bits(&bs, 0, 1); /* pps_slice_chroma_qp_offsets_present_flag */
    bs_put_bits(&bs, 0, 1); /* weighted_pred_flag */
    bs_put_bits(&bs, 0, 1); /* weighted_bipred_flag */
    bs_put_bits(&bs, 0, 1); /* transquant_bypass_enabled_flag */
    bs_put_bits(&bs, 0, 1); /* tiles_enabled_flag */
    bs_put_bits(&bs, 0, 1); /* entropy_coding_sync_enabled_flag */
    bs_put_bits(&bs, 1, 1); /* pps_loop_filter_across_slices_enabled_flag */
    bs_put_bits(&bs, 0, 1); /* deblocking_filter_control_present_flag */
    bs_put_bits(&bs, 0, 1); /* pps_scaling_list_data_present_flag */
    bs_put_bits(&bs, 0, 1); /* lists_modification_present_flag */
    bs_put_ue(&bs, 0); /* log2_parallel_merge_level_minus2 */
    bs_put_bits(&bs, 0, 1); /* slice_segment_header_extension_present_flag */
    bs_put_bits(&bs, 0, 1); /* pps_extension_present_flag */

    bs_rbsp_trailing(&bs);
    const uint8_t hdr[2] = { (uint8_t)(34U << 1), 0x01 };
    return bs_to_annexb(&bs, hdr, 2, out, out_cap);
}

size_t tr_vaapi_pack_hevc_slice_hdr(const tr_vaapi_ctx_t *enc, bool is_idr,
                                    uint8_t *out, size_t out_cap, uint32_t *out_bits) {
    tr_bs_t bs;
    bs_init(&bs);

    bs_put_bits(&bs, 1, 1);
    if (is_idr) {
        bs_put_bits(&bs, 0, 1);
    }
    const bool use_gpb = (enc->va_entrypoint == VAEntrypointEncSliceLP);
    bs_put_ue(&bs, 0);
    bs_put_ue(&bs, is_idr ? 2U : (use_gpb ? 0U : 1U));
    if (!is_idr) {
        bs_put_bits(&bs, (uint32_t)(enc->poc & 0xFF), 8);
        bs_put_bits(&bs, 1, 1);
        bs_put_bits(&bs, 0, 1);
        if (use_gpb) {
            bs_put_bits(&bs, 0, 1);
        }
        bs_put_ue(&bs, 0);
    }
    bs_put_se(&bs, 0);
    bs_put_bits(&bs, 1, 1);
    bs_rbsp_trailing(&bs);

    const uint8_t hdr[2] = { (uint8_t)((is_idr ? 19U : 1U) << 1), 0x01U };
    return pack_slice_annexb(&bs, hdr, 2, out, out_cap, out_bits);
}
