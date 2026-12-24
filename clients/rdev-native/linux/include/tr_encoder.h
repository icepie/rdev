#pragma once

#include "tr_capture.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TR_CODEC_H264 = 0,
    TR_CODEC_HEVC = 1,
} tr_codec_t;

typedef struct {
    tr_codec_t codec;
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t bitrate_bps;
    uint8_t h264_profile_idc; /* 66=Baseline, 77=Main, 100=High */
    uint8_t h264_profile_iop; /* bit 0x80 = constraint_set1_flag */
    int preferred_render_idx; /* >= 128 for /dev/dri/renderD<N>, 0 = auto */
} tr_encoder_cfg_t;

typedef struct {
    const uint8_t *data;      /* Annex-B NAL bitstream */
    size_t size;
    int64_t pts_us;
    bool is_keyframe;
    double encode_ms;
} tr_encoded_pkt_t;

typedef void (*tr_packet_cb)(const tr_encoded_pkt_t *pkt, void *userdata);

typedef struct tr_encoder tr_encoder_t;

/* Create video encoder (auto-selects NVENC, VA-API, or software H.264 fallback). */
tr_encoder_t *tr_encoder_create(const tr_encoder_cfg_t *cfg,
                                tr_packet_cb on_pkt, void *userdata);

/* Encode one captured frame (DMA-BUF or SHM XRGB/ARGB). Returns 0 on success. */
int tr_encoder_encode(tr_encoder_t *enc, const tr_frame_t *frame, bool force_idr);

/* Update target bitrate dynamically (called from TailRTC BWE callback). Returns 0 on success. */
int tr_encoder_set_bitrate(tr_encoder_t *enc, uint32_t bitrate_bps);

/* Human-readable backend tag for diagnostics ("nvenc_h264", "vaapi_h264", "sw_x264", "sw_openh264"). */
const char *tr_encoder_backend_name(const tr_encoder_t *enc);

/* Active codec currently produced by the encoder instance. */
tr_codec_t tr_encoder_codec(const tr_encoder_t *enc);

/* Probe whether a hardware HEVC encoder is available on this machine. */
bool tr_encoder_supports_hevc(void);

typedef struct {
    const char *backend; /* "nvenc", "vaapi", "sw_h264", or "none" */
    bool h264;
    bool hevc;
    char vendor[64];
} tr_encoder_probe_t;

/* Probe available encoder backend, codecs, and driver/library vendor. */
void tr_encoder_probe(tr_encoder_probe_t *out);

void tr_encoder_destroy(tr_encoder_t *enc);

#ifdef __cplusplus
}
#endif
