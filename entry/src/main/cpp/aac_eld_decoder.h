/*
 * HarmonyCast - AirPlay receiver for HarmonyOS
 * Copyright (C) 2026  HarmonyCast contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

/*
 * AAC-ELD decoder (AirPlay mirroring audio, ct = 8).
 *
 * HarmonyOS only exposes OH_AACProfile LC/HE/HE_V2 - there is no ER AAC ELD
 * (AOT 39) anywhere in the platform decoder - so we carry Fraunhofer FDK-AAC
 * and drive its raw-access-unit path directly.
 */

#ifndef HARMONYCAST_AAC_ELD_DECODER_H
#define HARMONYCAST_AAC_ELD_DECODER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Raw AAC access units. ct=4 is AAC-LC, ct=8 is AAC-ELD. */
void *aac_raw_decoder_create(int ct, int sample_rate, int channels, int frame_samples);
int aac_raw_decoder_decode(void *handle, const uint8_t *data, size_t len,
                           int16_t *out_pcm, int out_samples_per_channel);
void aac_raw_decoder_destroy(void *handle);

/* Creates an ELD decoder for one stream. frame_samples is the ELD frame
 * length in samples per channel (480 for the 44.1 kHz mirroring profile).
 * Returns the decoder handle on success or NULL on failure. */
void *aac_eld_decoder_create(int sample_rate, int channels, int frame_samples);

void aac_eld_decoder_destroy(void *handle);

/* Decodes one raw ELD access unit into interleaved s16 PCM. out_pcm must hold
 * out_samples_per_channel * channels samples. Returns the number of samples
 * per channel written, or -1 when the frame could not be decoded. */
int aac_eld_decoder_decode(void *handle, const uint8_t *data, size_t len,
                           int16_t *out_pcm, int out_samples_per_channel);

/* Drops decoder state after a stream discontinuity. */
void aac_eld_decoder_reset(void *handle);

#ifdef __cplusplus
}
#endif

#endif /* HARMONYCAST_AAC_ELD_DECODER_H */
