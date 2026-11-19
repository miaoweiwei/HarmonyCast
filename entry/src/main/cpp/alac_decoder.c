/*
 * HarmonyCast - AirPlay receiver for HarmonyOS
 * Minimal Apple Lossless (ALAC) decoder.
 *
 * AirPlay mirroring sends audio as ALAC (ct = 2, 44100/16/2, spf = 352). HarmonyOS
 * has no ALAC decoder, so we decode here. Very often, however, Mac/iOS mirroring
 * actually uses plain PCM (ct = 1); both paths are handled.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alac_decoder.h"

#include <stdlib.h>
#include <string.h>

/* ---------------- bit reader ---------------- */

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t pos;
    uint32_t bitbuf;
    int bitcnt;
    int error;
} BitReader;

static void br_init(BitReader *br, const uint8_t *data, size_t size) {
    br->data = data;
    br->size = size;
    br->pos = 0;
    br->bitbuf = 0;
    br->bitcnt = 0;
    br->error = 0;
}

static inline uint32_t br_bit(BitReader *br) {
    if (br->bitcnt == 0) {
        if (br->pos >= br->size) { br->error = 1; return 0; }
        br->bitbuf = br->data[br->pos++];
        br->bitcnt = 8;
    }
    br->bitcnt--;
    return (br->bitbuf >> br->bitcnt) & 1u;
}

static uint32_t br_bits(BitReader *br, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v = (v << 1) | br_bit(br);
    return v;
}

static int32_t br_sbits(BitReader *br, int n) {
    uint32_t v = br_bits(br, n);
    if (n < 32 && (v & (1u << (n - 1)))) v |= ~((1u << n) - 1u);
    return (int32_t) v;
}

/* Counts consecutive zero bits followed by a one bit (Therm/rice prefix). */
static uint32_t br_unary(BitReader *br) {
    uint32_t n = 0;
    while (br_bit(br) == 0) {
        if (br->error != 0) return n;
        if (n >= 31) return 31;
        n++;
    }
    return n;
}

/* ---------------- decoder state ---------------- */

#define ALAC_MAX_CHANNELS 2
#define ALAC_MAX_SAMPLES 4096

typedef struct {
    int sample_size;
    int channels;
    int32_t *predict_error[ALAC_MAX_CHANNELS];
    int16_t *output[ALAC_MAX_CHANNELS];
    int16_t coefs[32];
    int num_coefs;
} AlacContext;

void *alac_decoder_create(int sample_rate, int channels) {
    (void) sample_rate;
    if (channels <= 0 || channels > ALAC_MAX_CHANNELS) channels = 2;
    AlacContext *ctx = (AlacContext *) calloc(1, sizeof(AlacContext));
    if (ctx == NULL) return NULL;
    ctx->sample_size = 16;
    ctx->channels = channels;
    ctx->num_coefs = 0;
    for (int c = 0; c < ALAC_MAX_CHANNELS; c++) {
        ctx->predict_error[c] = (int32_t *) calloc(ALAC_MAX_SAMPLES, sizeof(int32_t));
        ctx->output[c] = (int16_t *) calloc(ALAC_MAX_SAMPLES, sizeof(int16_t));
        if (ctx->predict_error[c] == NULL || ctx->output[c] == NULL) {
            alac_decoder_destroy(ctx);
            return NULL;
        }
    }
    return ctx;
}

void alac_decoder_destroy(void *handle) {
    AlacContext *ctx = (AlacContext *) handle;
    if (ctx == NULL) return;
    for (int c = 0; c < ALAC_MAX_CHANNELS; c++) {
        free(ctx->predict_error[c]);
        free(ctx->output[c]);
    }
    free(ctx);
}

/* Undo rice coding into predict_error[channel]; returns number of samples. */
static int32_t rice_decompress(BitReader *br, int32_t *dst, int32_t num_samples,
                               int bps, int rice_history_mult, int rice_initial_history,
                               int rice_limit, int sample_size,
                               int chan, int channels) {
    int32_t history = rice_initial_history;
    int sign_modifier = 0;
    for (int32_t i = 0; i < num_samples; i++) {
        int k = 31 - __builtin_clz((uint32_t) ((history >> 9) + 3));
        if (k > rice_limit) k = rice_limit;
        if (k < 0) k = 0;
        int32_t x = (int32_t) br_unary(br);
        if (k != 0) x = (x << k) | (int32_t) br_bits(br, k);
        if (br->error != 0) return i;
        int32_t val = (x + 1) >> 1;
        if ((x & 1) != 0) val = -val;
        val += sign_modifier;
        if (val < (-((int32_t) 1 << (sample_size - 1)))) val = 0;
        if (val > (((int32_t) 1 << (sample_size - 1)) - 1)) val = 0;
        dst[i] = val;
        history += (val * rice_history_mult) - ((history * rice_history_mult) >> 9);
        if (history <= 0) history = 0;
        if (history > 0xFFFF) history = 0xFFFF;
    }
    (void) bps;
    (void) chan;
    (void) channels;
    return num_samples;
}

/* Inverse adaptive FIR prediction (Apple ALAC convention). */
static void predictor_decompress_fir_adapt(AlacContext *ctx, int16_t *out, int32_t *error_buffer,
                                          uint32_t buffer_out, int readsamplesize,
                                          int16_t *predictor_coef_table, int predictor_coef_num,
                                          int predictor_quantitization) {
    if (predictor_coef_num == 0) {
        for (uint32_t i = 0; i < buffer_out; i++) out[i] = (int16_t) error_buffer[i];
        return;
    }
    int32_t sign_modifier = 0;
    uint32_t i;
    for (i = 0; i < (uint32_t) predictor_coef_num && i < buffer_out; i++) {
        out[i] = (int16_t) error_buffer[i];
    }
    for (; i < buffer_out; i++) {
        int32_t error_val = error_buffer[i];
        if (sign_modifier > 0) {
            error_val += sign_modifier;
            sign_modifier = 0;
        }
        int32_t sum = 0;
        /* ALAC stores coefficients as int16 in file order; use int32 accumulation. */
        for (int j = 0; j < predictor_coef_num; j++) {
            sum += ((int32_t) out[i - j - 1]) * ((int32_t) predictor_coef_table[j]);
        }
        sum = (sum + (1 << (predictor_quantitization - 1))) >> predictor_quantitization;
        int32_t val = error_val + sum;
        if (val > 0xFFFF) sign_modifier = 1;
        out[i] = (int16_t) val;
        /* Adapt coefficients exactly as Apple does. */
        if (error_val > 0) {
            for (int j = predictor_coef_num - 1; j >= 0; j--) {
                int32_t diff = out[i - j - 1] * ((error_val >> readsamplesize) + 1);
                int32_t c = predictor_coef_table[j] - diff;
                if (c < -32768) c = -32768;
                if (c > 32767) c = 32767;
                predictor_coef_table[j] = (int16_t) c;
            }
        } else if (error_val < 0) {
            for (int j = predictor_coef_num - 1; j >= 0; j--) {
                int32_t diff = out[i - j - 1] * ((error_val >> readsamplesize) - 1);
                int32_t c = predictor_coef_table[j] - diff;
                if (c < -32768) c = -32768;
                if (c > 32767) c = 32767;
                predictor_coef_table[j] = (int16_t) c;
            }
        }
    }
    (void) ctx;
}

/* ---------------- frame decode ---------------- */

int alac_decoder_decode(void *handle, const uint8_t *frame, size_t frame_len,
                        int16_t *out_pcm, int out_samples_per_channel) {
    AlacContext *ctx = (AlacContext *) handle;
    if (ctx == NULL || frame == NULL || frame_len < 4) return -1;
    BitReader br;
    br_init(&br, frame, frame_len);
    uint32_t element = br_bits(&br, 3);
    if (element != 0) {
        /* 0 = SCE (single channel element); AirPlay stereo uses one element with
         * 2 channels declared in the frame header. */
        return -1;
    }
    br_bits(&br, 4);           /* unused */
    uint32_t has_size = br_bits(&br, 12);
    (void) has_size;
    uint32_t sample_count;
    uint32_t bit_flag = br_bit(&br);
    if (bit_flag != 0) {
        sample_count = br_bits(&br, 32);
    } else {
        sample_count = 4096;
    }
    if (sample_count == 0 || sample_count > ALAC_MAX_SAMPLES) return -1;
    if (out_samples_per_channel < (int) sample_count) return -1;

    int channels = ctx->channels;
    int16_t coef_tables[ALAC_MAX_CHANNELS][32];
    int coef_nums[ALAC_MAX_CHANNELS];
    int shifts[ALAC_MAX_CHANNELS];
    int32_t shift_needed[ALAC_MAX_CHANNELS];
    uint32_t mix_bits[ALAC_MAX_CHANNELS];
    uint32_t header_bytes[ALAC_MAX_CHANNELS];
    memset(coef_tables, 0, sizeof(coef_tables));
    memset(coef_nums, 0, sizeof(coef_nums));
    memset(shifts, 0, sizeof(shifts));
    memset(shift_needed, 0, sizeof(shift_needed));
    memset(mix_bits, 0, sizeof(mix_bits));
    memset(header_bytes, 0, sizeof(header_bytes));

    int prediction_type = 0;
    for (int c = 0; c < channels; c++) {
        mix_bits[c] = br_bits(&br, 8);
        uint32_t pred_bits = br_bits(&br, 8);
        prediction_type = (int) br_bit(&br);
        uint32_t shift_flag = br_bit(&br);
        if (shift_flag != 0) shifts[c] = (int) br_sbits(&br, 8);
        if (pred_bits > 0) {
            int n = (int) pred_bits;
            if (n > 32) n = 32;
            coef_nums[c] = n;
            for (int i = 0; i < n; i++) coef_tables[c][i] = (int16_t) br_sbits(&br, 16);
        }
        if (br.error != 0) return -1;
        header_bytes[c] = (uint32_t) br.pos;
    }

    /* Rice parameters and residuals. */
    int rice_history_mult = 40;
    int rice_initial_history = 10;
    int rice_limit = 14;
    uint32_t pb = 40, mb = 10, kb = 14;

    for (int c = 0; c < channels; c++) {
        if (br_bit(&br) != 0) {
            /* partitioned rice */
            uint32_t partition_count = pb;
            uint32_t partition_size = sample_count / partition_count;
            if (partition_size == 0) { partition_count = 1; partition_size = sample_count; }
            uint32_t *rice_params = (uint32_t *) calloc(partition_count, sizeof(uint32_t));
            if (rice_params == NULL) return -1;
            rice_params[0] = mb;
            for (uint32_t p = 1; p < partition_count; p++) {
                uint32_t v = br_bits(&br, 4);
                if (v == 15) v += br_bits(&br, kb);
                rice_params[p] = v;
            }
            uint32_t sample_index = 0;
            for (uint32_t p = 0; p < partition_count; p++) {
                uint32_t count = partition_size;
                if (sample_index + count > sample_count) count = sample_count - sample_index;
                rice_decompress(&br, ctx->predict_error[c] + sample_index, (int32_t) count,
                                16, rice_history_mult, rice_initial_history,
                                (int) rice_params[p], ctx->sample_size, c, channels);
                sample_index += count;
            }
            free(rice_params);
            if (br.error != 0) return -1;
        } else {
            rice_decompress(&br, ctx->predict_error[c], (int32_t) sample_count,
                            16, rice_history_mult, rice_initial_history,
                            rice_limit, ctx->sample_size, c, channels);
            if (br.error != 0) return -1;
        }
    }

    /* Undo prediction into output buffers. */
    for (int c = 0; c < channels; c++) {
        if (prediction_type == 0) {
            /* simple prediction with a single 16-bit coefficient */
            int16_t coef = coef_nums[c] > 0 ? coef_tables[c][0] : 0;
            for (uint32_t i = 0; i < sample_count; i++) {
                int32_t v = ctx->predict_error[c][i];
                if (i > 0 && coef != 0) v += ((int32_t) ctx->output[c][i - 1] * coef) >> 9;
                ctx->output[c][i] = (int16_t) v;
            }
        } else {
            predictor_decompress_fir_adapt(ctx, ctx->output[c], ctx->predict_error[c],
                                           sample_count, 9, coef_tables[c],
                                           coef_nums[c], 9);
        }
        if (shifts[c] != 0) {
            int sh = shifts[c];
            for (uint32_t i = 0; i < sample_count; i++) {
                int32_t v = ctx->output[c][i];
                v = (sh > 0) ? (v << sh) : (v >> (-sh));
                ctx->output[c][i] = (int16_t) v;
            }
        }
    }

    /* Interleave as s16le. */
    for (uint32_t i = 0; i < sample_count; i++) {
        for (int c = 0; c < channels; c++) {
            out_pcm[i * channels + c] = ctx->output[c][i];
        }
    }
    return (int) sample_count;
}
