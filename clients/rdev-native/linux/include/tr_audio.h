#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*tr_audio_pkt_cb)(const uint8_t *opus_data, size_t opus_len,
                                int64_t pts_us, void *userdata);

typedef struct tr_audio tr_audio_t;

/* PipeWire sink-loopback capture (48kHz F32 stereo) -> shared TailOpus 128kbps encoder. */
tr_audio_t *tr_audio_create(tr_audio_pkt_cb on_opus_pkt, void *userdata);
int tr_audio_start(tr_audio_t *audio);
void tr_audio_stop(tr_audio_t *audio);
void tr_audio_destroy(tr_audio_t *audio);

#ifdef __cplusplus
}
#endif
