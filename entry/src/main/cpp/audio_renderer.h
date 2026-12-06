#ifndef AUDIO_RENDERER_H
#define AUDIO_RENDERER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Push decoded PCM (s16le, interleaved) into the renderer ring buffer. */
void audio_renderer_push_pcm(const uint8_t *data, size_t len, int sample_rate, int channels);

/* Announced stream format used for subsequent AirPlay audio frames. */
void audio_renderer_set_format(int sample_rate, int channels, int samples_per_frame);

/* Push one AirPlay frame; ct 1 = PCM, 2 = ALAC, 4/8 = AAC / AAC-ELD. */
void audio_renderer_push_compressed(const uint8_t *data, size_t len, int ct);

/* AirPlay volume in dB; -144 is mute, 0 is unity gain. Cached before renderer creation. */
void audio_renderer_set_volume_db(double volume_db);
double audio_renderer_get_volume_db(void);

/* Local playback switch; keeps draining the stream and preserves AirPlay volume. */
void audio_renderer_set_enabled(int enabled);

/* Drop buffered PCM (called on audio flush). */
void audio_renderer_flush(void);

/* Tear the OHAudio renderer down. */
void audio_renderer_destroy(void);

/* Cumulative counters for diagnostics. */
void audio_renderer_get_stats(uint64_t *pcm_bytes, uint64_t *dropped, int32_t *peak);

int32_t OH_AudioRenderer_GetPeak(void);

#ifdef __cplusplus
}
#endif

#endif
