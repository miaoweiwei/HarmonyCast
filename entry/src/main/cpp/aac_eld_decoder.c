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
 * Raw AAC-LC music and AAC-ELD mirroring decoder using FDK-AAC.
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
} raw_aac_t;

static int frequency_index(int sample_rate) {
    static const int kRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                   22050, 16000, 12000, 11025, 8000, 7350};
    for (int i = 0; i < 13; i++) {
        if (kRates[i] == sample_rate) {
            return i;
        }
    }
    return -1;
}

/* Builds the ELD AudioSpecificConfig for a raw-access-unit stream:
 *   audioObjectType 39 (escaped as 31 + 6 bits),
 *   samplingFrequencyIndex, channelConfiguration,
 *   frameLengthFlag (1 = 480 samples), 3 resilience flags, ldSbrPresentFlag.
 * 44.1 kHz stereo with 480-sample frames gives F8 E8 50 00; the trailing 0x00 carries the ELDEXT_TERM nibble that
 * FDK requires (a 3-byte ASC fails ConfigRaw with AAC_DEC_UNKNOWN 0x0005). */
static int build_eld_asc(unsigned char *asc, int sfi, int channels, int frame_samples) {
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

void *aac_raw_decoder_create(int ct, int sample_rate, int channels, int frame_samples) {
    int sfi = frequency_index(sample_rate);
    if (sfi < 0 || channels < 1 || channels > 2) return NULL;
    unsigned char asc[8];
    unsigned int asc_len;
    if (ct == 4) {
        /* AAC-LC (AOT 2), indexed rate, mono/stereo, default 1024-sample frames. */
        asc[0] = (unsigned char) (0x10 | (sfi >> 1));
        asc[1] = (unsigned char) (((sfi & 1) << 7) | (channels << 3));
        asc_len = 2;
    } else if (ct == 8) {
        asc_len = build_eld_asc(asc, sfi, channels, frame_samples);
    } else {
        return NULL;
    }
    raw_aac_t *d = (raw_aac_t *) calloc(1, sizeof(raw_aac_t));
    if (d == NULL) return NULL;

    d->dec = aacDecoder_Open(TT_MP4_RAW, 1);
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG, "AAC open=%{public}d", d->dec != NULL);
    if (d->dec == NULL) {
        free(d);
        return NULL;
    }

    UCHAR *conf[1];
    UINT conf_len[1];
    conf[0] = asc;
    conf_len[0] = (UINT) asc_len;
    AAC_DECODER_ERROR cfg_err = aacDecoder_ConfigRaw(d->dec, conf, conf_len);
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG, "AAC ct=%{public}d config rc=%{public}d", ct, (int) cfg_err);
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
    return d;
}

void aac_raw_decoder_destroy(void *handle) {
    raw_aac_t *d = (raw_aac_t *) handle;
    if (d == NULL) return;
    if (d->dec != NULL) aacDecoder_Close(d->dec);
    free(d);
}

void aac_eld_decoder_reset(void *handle) {
    raw_aac_t *d = (raw_aac_t *) handle;
    if (d == NULL || d->dec == NULL) return;
    aacDecoder_SetParam(d->dec, AAC_TPDEC_CLEAR_BUFFER, 1);
}

int aac_raw_decoder_decode(void *handle, const uint8_t *data, size_t len,
                           int16_t *out_pcm, int out_samples_per_channel) {
    raw_aac_t *d = (raw_aac_t *) handle;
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
    if (!si || si->sampleRate != d->sample_rate || si->numChannels != d->channels ||
        si->frameSize <= 0 || si->frameSize > out_samples_per_channel) return -1;
    return si->frameSize;
}

void *aac_eld_decoder_create(int sample_rate, int channels, int frame_samples) {
    return aac_raw_decoder_create(8, sample_rate > 0 ? sample_rate : 44100,
                                  channels > 0 ? channels : 2, frame_samples > 0 ? frame_samples : 480);
}

void aac_eld_decoder_destroy(void *handle) {
    aac_raw_decoder_destroy(handle);
}

int aac_eld_decoder_decode(void *handle, const uint8_t *data, size_t len,
                           int16_t *out_pcm, int out_samples_per_channel) {
    return aac_raw_decoder_decode(handle, data, len, out_pcm, out_samples_per_channel);
}
