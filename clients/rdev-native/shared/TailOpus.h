#ifndef TAILOPUS_H
#define TAILOPUS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * TailOpus: Self-contained C11 RFC 6716 CELT-only Opus encoder.
 * Fixed format: 48 kHz, 20 ms (960 samples/ch), stereo (2 ch), Fullband (21 bands, TOC 0xFC).
 */
typedef struct TailOpusEncoder TailOpusEncoder;

/*
 * Create encoder for 48 kHz stereo PCM at target bitrate_bps (clamped to [16000, 192000]).
 * Returns NULL if sample_rate != 48000, channels != 2, or allocation fails.
 */
TailOpusEncoder* tailopus_create(int sample_rate, int channels, int bitrate_bps);

/* Destroy encoder and free all associated memory. Safe to pass NULL. */
void tailopus_destroy(TailOpusEncoder* st);

/*
 * Encode one 20 ms stereo float frame (interleaved L/R, frame_size must be 960).
 * Writes a complete RFC 6716 Opus packet (TOC 0xFC + CELT payload) into `out`.
 * Returns packet length in bytes (> 0) on success, or -1 on error (e.g. invalid args or max_bytes < 4).
 */
int tailopus_encode_float(TailOpusEncoder* st, const float* pcm, int frame_size,
                          uint8_t* out, int max_bytes);

/*
 * Encode one 20 ms stereo int16_t frame (interleaved L/R, frame_size must be 960).
 * Scales int16_t [-32768, 32767] via (float)pcm[i] * (1.0f / 32768.0f).
 * Writes a complete RFC 6716 Opus packet (TOC 0xFC + CELT payload) into `out`.
 * Returns packet length in bytes (> 0) on success, or -1 on error.
 */
int tailopus_encode_i16(TailOpusEncoder* st, const int16_t* pcm, int frame_size,
                        uint8_t* out, int max_bytes);

#ifdef __cplusplus
}
#endif

#endif /* TAILOPUS_H */
