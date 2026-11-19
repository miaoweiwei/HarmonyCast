#ifndef ALAC_DECODER_H
#define ALAC_DECODER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Create an ALAC decoder for 16-bit stereo output. Returns an opaque handle. */
void *alac_decoder_create(int sample_rate, int channels);
void alac_decoder_destroy(void *handle);

/*
 * Decode one ALAC frame (the payload of a ct=2 AirPlay audio packet, without the
 * RTP/LATM header). Writes interleaved s16le PCM into out_pcm and returns the
 * number of samples PER CHANNEL written, or -1 on error.
 * out_pcm must hold at least out_samples_per_channel * channels * 2 bytes.
 */
int alac_decoder_decode(void *handle, const uint8_t *frame, size_t frame_len,
                        int16_t *out_pcm, int out_samples_per_channel);

#ifdef __cplusplus
}
#endif

#endif
