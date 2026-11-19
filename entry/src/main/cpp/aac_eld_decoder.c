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
 * AAC-ELD decoder wrapper around FDK-AAC.
 *
 * AirPlay screen mirroring sends its audio as ct = 8, i.e. ER AAC ELD (AOT 39)
 * raw access units at 44.1 kHz stereo with 480 samples per frame. HarmonyOS
 * has no ELD profile in OH_AACProfile, so FDK-AAC does the work here.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "aac_eld_decoder.h"

#include <stdlib.h>
#include <string.h>

#include <hilog/log.h>

#include "aacdecoder_lib.h"

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0001
#define LOG_TAG "HarmonyCast"

typedef struct {
    HANDLE_AACDECODER dec;
    int sample_rate;
    int channels;
    int frame_samples;
} aac_eld_t;

/* Builds the ELD AudioSpecificConfig for a raw-access-unit stream:
 *   audioObjectType 39 (escaped as 31 + 6 bits),
 *   samplingFrequencyIndex, channelConfiguration,
 *   frameLengthFlag (1 = 480 samples), 3 resilience flags, ldSbrPresentFlag.
 * 44.1 kHz stereo with 480-sample frames gives F8 E8 50 00; the trailing 0x00 carries the ELDEXT_TERM nibble that
 * FDK requires (a 3-byte ASC fails ConfigRaw with AAC_DEC_UNKNOWN 0x0005). */
static int build_eld_asc(unsigned char *asc, int sample_rate, int channels, int frame_samples) {
    static const int kRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                   22050, 16000, 12000, 11025, 8000, 7350};
    int sfi = -1;
    for (int i = 0; i < 13; i++) {
        if (kRates[i] == sample_rate) {
            sfi = i;
            break;
        }
    }
    if (sfi < 0) return -1;
    unsigned long long acc = 0;
    int n = 0;
    acc = (acc << 5) | 31u;            /* AOT escape */
    n += 5;
    acc = (acc << 6) | 7u;             /* 39 - 32 */
    n += 6;
    acc = (acc << 4) | (unsigned) sfi;
    n += 4;
    acc = (acc << 4) | (unsigned) (channels & 0x0F);
    n += 4;
    acc = (acc << 1) | (frame_samples == 480 ? 1u : 0u);
    n += 1;
    acc = (acc << 3);                  /* aacSection/Scalefactor/Spectral resilience off */
    n += 3;
    acc = (acc << 1);                  /* ldSbrPresentFlag = 0 */
    n += 1;
    acc = (acc << 4);                  /* ELDEXT_TERM (eldExtType = 0) ends the ELD extension list */
    n += 4;
    while ((n & 7) != 0) {
        acc = (acc << 1);
        n += 1;
    }
    int bytes = n / 8;
    for (int i = 0; i < bytes; i++) {
        asc[i] = (unsigned char) ((acc >> (n - 8 * (i + 1))) & 0xFFu);
    }
    return bytes;
}

void *aac_eld_decoder_create(int sample_rate, int channels, int frame_samples) {
    if (sample_rate <= 0) sample_rate = 44100;
    if (channels <= 0) channels = 2;
    if (frame_samples <= 0) frame_samples = 480;

    aac_eld_t *d = (aac_eld_t *) calloc(1, sizeof(aac_eld_t));
    if (d == NULL) return NULL;

    unsigned char asc[8];
    int asc_len = build_eld_asc(asc, sample_rate, channels, frame_samples);
    if (asc_len <= 0) {
        free(d);
        return NULL;
    }

    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG, "eld create sr=%{public}d ch=%{public}d fs=%{public}d asc_len=%{public}d asc=%{public}02x %{public}02x %{public}02x",
                 sample_rate, channels, frame_samples, asc_len, asc[0], asc[1], asc[2]);

    d->dec = aacDecoder_Open(TT_MP4_RAW, 1);
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG, "eld open=%{public}d", d->dec != NULL);
    if (d->dec == NULL) {
        free(d);
        return NULL;
    }

    UCHAR *conf[1];
    UINT conf_len[1];
    conf[0] = asc;
    conf_len[0] = (UINT) asc_len;
    AAC_DECODER_ERROR cfg_err = aacDecoder_ConfigRaw(d->dec, conf, conf_len);
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG, "eld config rc=%{public}d", (int) cfg_err);
    if (cfg_err != AAC_DEC_OK) {
        aacDecoder_Close(d->dec);
        free(d);
        return NULL;
    }

    /* Interleaved s16 output, no downmix, limiter auto (off for low delay). */
    aacDecoder_SetParam(d->dec, AAC_PCM_OUTPUT_CHANNEL_MAPPING, 1);
    aacDecoder_SetParam(d->dec, AAC_PCM_LIMITER_ENABLE, 0);

    d->sample_rate = sample_rate;
    d->channels = channels;
    d->frame_samples = frame_samples;
    return d;
}

void aac_eld_decoder_destroy(void *handle) {
    aac_eld_t *d = (aac_eld_t *) handle;
    if (d == NULL) return;
    if (d->dec != NULL) aacDecoder_Close(d->dec);
    free(d);
}

void aac_eld_decoder_reset(void *handle) {
    aac_eld_t *d = (aac_eld_t *) handle;
    if (d == NULL || d->dec == NULL) return;
    aacDecoder_SetParam(d->dec, AAC_TPDEC_CLEAR_BUFFER, 1);
}

int aac_eld_decoder_decode(void *handle, const uint8_t *data, size_t len,
                           int16_t *out_pcm, int out_samples_per_channel) {
    aac_eld_t *d = (aac_eld_t *) handle;
    if (d == NULL || d->dec == NULL || data == NULL || len == 0 || out_pcm == NULL) return -1;

    /* FDK takes a non-const pointer but only reads from it. */
    UCHAR *in = (UCHAR *) (void *) data;
    UINT in_size = (UINT) len;
    UINT valid = (UINT) len;
    AAC_DECODER_ERROR err = aacDecoder_Fill(d->dec, &in, &in_size, &valid);
    if (err != AAC_DEC_OK) return -1;

    int cap = out_samples_per_channel * d->channels;
    err = aacDecoder_DecodeFrame(d->dec, (INT_PCM *) out_pcm, cap, 0);
    if (err != AAC_DEC_OK) return -1;

    CStreamInfo *si = aacDecoder_GetStreamInfo(d->dec);
    if (si == NULL) return -1;
    return si->frameSize;
}
