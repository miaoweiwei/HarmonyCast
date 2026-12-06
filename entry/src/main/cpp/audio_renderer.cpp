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
 * Audio path.
 *
 * PCM (ct = 1), ALAC (ct = 2), AAC-LC (ct = 4) and AAC-ELD (ct = 8) feed the PCM ring buffer
 * drained by the OHAudio renderer.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "audio_renderer.h"
#include "alac_decoder.h"
#include "aac_eld_decoder.h"
#include "cast_bridge.h"

#include <hilog/log.h>
#include <multimedia/player_framework/native_avcodec_audiocodec.h>
#include <multimedia/player_framework/native_avformat.h>
#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcodec_base.h>
#include <ohaudio/native_audiostream_base.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <ohaudio/native_audiorenderer.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <ctime>
#include <mutex>
#include <vector>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0001
#define LOG_TAG "HarmonyCast"

namespace {

constexpr int kRingBytes = 1 << 19;   /* 512 KB PCM: ~2.7 s at 48 kHz stereo s16. */
constexpr int kMaxSamplesPerChannel = 4096;

struct AudioState {
    std::mutex lock;
    OH_AudioRenderer *renderer = nullptr;
    bool renderer_started = false;
    std::atomic<bool> playback_enabled{true};
    double volume_db = 0.0;
    float volume_gain = 1.0f;
    int sample_rate = 44100;
    int channels = 2;
    int ct = -1;
    void *alac = nullptr;
    void *aac = nullptr;
    int input_rate = 44100;
    int input_channels = 2;
    int eld_frame_samples = 480;
    uint64_t pcm_bytes = 0;
    uint64_t bytes_dropped = 0;
    uint64_t frames = 0;
    uint64_t aac_errors = 0;
    uint64_t aac_frames = 0;
    uint64_t aac_samples = 0;
    uint64_t trims = 0;
    std::atomic<int32_t> peak{0};
    std::atomic<bool> restart_requested{false};
    std::atomic<uint64_t> write_calls{0};
    uint64_t watch_calls = 0;
    int64_t watch_ms = 0;
    int32_t stream_state = -1;
    float stream_volume = -1.0f;
    uint64_t restarts = 0;
    uint64_t stalled_checks = 0;
    std::vector<uint8_t> ring = std::vector<uint8_t>(kRingBytes);
    // Only trimming, flushing and the device callback compete for the read cursor.
    std::mutex ring_consumer;
    std::atomic<uint64_t> ring_write{0};
    std::atomic<uint64_t> ring_read{0};
    std::vector<int16_t> pcm = std::vector<int16_t>(kMaxSamplesPerChannel * 2);
};

AudioState g_audio;

/* Called with g_audio.lock on format changes, flush and teardown. */
void clear_decoder_locked() {
    alac_decoder_destroy(g_audio.alac);
    g_audio.alac = nullptr;
    aac_raw_decoder_destroy(g_audio.aac);
    g_audio.aac = nullptr;
    g_audio.ct = -1;
    g_audio.aac_frames = 0;
    g_audio.aac_samples = 0;
    g_audio.aac_errors = 0;
}

/* ---------------- PCM ring buffer ---------------- */

inline uint64_t ring_used() {
    return g_audio.ring_write.load(std::memory_order_acquire) -
           g_audio.ring_read.load(std::memory_order_acquire);
}

void ring_push(const uint8_t *src, size_t len) {
    AudioState &a = g_audio;
    if (len > kRingBytes) {
        a.bytes_dropped += len;
        return;
    }
    a.pcm_bytes += len;
    if (!a.playback_enabled.load(std::memory_order_acquire)) return;
    /* Latency trim: if the buffer drifts far behind real time, drop the oldest
       audio so sound stays close to the picture. Without this the backlog that
       builds up at session start (a burst of decoded frames) never drains. */
    size_t frame_bytes = (size_t) a.channels * sizeof(int16_t);
    size_t max_backlog = (a.sample_rate / 3) * frame_bytes;
    size_t target_backlog = (a.sample_rate / 8) * frame_bytes;
    size_t max_used = kRingBytes - len;
    size_t used = ring_used();
    if (used > max_backlog || used > max_used) {
        size_t drop;
        {
            std::lock_guard<std::mutex> consumer(a.ring_consumer);
            used = ring_used();
            size_t keep = std::min(used, max_used);
            if (used > max_backlog) keep = std::min(keep, target_backlog);
            drop = used - keep;
            a.ring_read.fetch_add(drop, std::memory_order_release);
        }
        if (drop > 0) {
            a.bytes_dropped += drop;
            if ((a.trims++ % 40) == 0) {
                OH_LOG_Print(LOG_APP, LOG_WARN, LOG_DOMAIN, LOG_TAG,
                             "audio trim backlog=%{public}d drop=%{public}d", (int) used, (int) drop);
            }
        }
    }
    uint64_t w = a.ring_write.load(std::memory_order_relaxed);
    size_t off = (size_t) (w % kRingBytes);
    size_t first = len < (kRingBytes - off) ? len : (kRingBytes - off);
    memcpy(a.ring.data() + off, src, first);
    if (first < len) memcpy(a.ring.data(), src + first, len - first);
    a.ring_write.store(w + len, std::memory_order_release);
}

/* ---------------- OHAudio render callback ---------------- */

OH_AudioData_Callback_Result OnWriteData(OH_AudioRenderer *renderer, void *userData,
                                        void *audioData, int32_t audioDataSize) {
    (void) renderer;
    (void) userData;
    AudioState &a = g_audio;
    a.write_calls.fetch_add(1, std::memory_order_relaxed);
    uint8_t *out = (uint8_t *) audioData;
    size_t want = (size_t) audioDataSize;
    size_t got = 0;
    // The device callback must never wait for a producer dropping old samples.
    std::unique_lock<std::mutex> consumer(a.ring_consumer, std::try_to_lock);
    while (consumer.owns_lock() && got < want) {
        uint64_t r = a.ring_read.load(std::memory_order_acquire);
        uint64_t w = a.ring_write.load(std::memory_order_acquire);
        if (r >= w) break;
        size_t avail = (size_t) (w - r);
        size_t chunk = (want - got) < avail ? (want - got) : avail;
        size_t off = (size_t) (r % kRingBytes);
        size_t first = chunk < (kRingBytes - off) ? chunk : (kRingBytes - off);
        memcpy(out + got, a.ring.data() + off, first);
        if (first < chunk) memcpy(out + got + first, a.ring.data(), chunk - first);
        got += chunk;
        a.ring_read.store(r + chunk, std::memory_order_release);
    }
    if (got < want) memset(out + got, 0, want - got);
    /* A mute may arrive while this callback is copying its last active samples. */
    if (!a.playback_enabled.load(std::memory_order_acquire)) memset(out, 0, want);
    int16_t *pcm = (int16_t *) audioData;
    int samples = audioDataSize / 2;
    int32_t peak = 0;
    for (int i = 0; i < samples; i++) {
        int32_t v = pcm[i];
        if (v < 0) v = -v;
        if (v > peak) peak = v;
    }
    a.peak.store(peak, std::memory_order_relaxed);
    return AUDIO_DATA_CALLBACK_RESULT_VALID;
}

void OnRendererError(OH_AudioRenderer *renderer, void *userData, OH_AudioStream_Result error) {
    (void) renderer;
    (void) userData;
    OH_LOG_Print(LOG_APP, LOG_ERROR, LOG_DOMAIN, LOG_TAG, "audio renderer error %{public}d", (int) error);
    /* The stream is unusable after an error: ask the push path to rebuild it. */
    g_audio.restart_requested.store(true, std::memory_order_release);
}

/* Focus loss / route change: the platform stops pulling audio from a stream that
   was interrupted, and a Bluetooth route change can leave the old stream silent.
   Both cases look exactly like a receiver with working video and no sound, so the
   renderer is rebuilt from the push path on the next frame. */
void OnInterrupt(OH_AudioRenderer *renderer, void *userData,
                 OH_AudioInterrupt_ForceType type, OH_AudioInterrupt_Hint hint) {
    (void) renderer;
    (void) userData;
    OH_LOG_Print(LOG_APP, LOG_WARN, LOG_DOMAIN, LOG_TAG,
                 "audio interrupted type=%{public}d hint=%{public}d", (int) type, (int) hint);
    g_audio.restart_requested.store(true, std::memory_order_release);
}

void OnOutputDeviceChange(OH_AudioRenderer *renderer, void *userData,
                          OH_AudioStream_DeviceChangeReason reason) {
    (void) renderer;
    (void) userData;
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG,
                 "audio output device changed reason=%{public}d", (int) reason);
    g_audio.restart_requested.store(true, std::memory_order_release);
}

int64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Caller must hold g_audio.lock. Some platform silence comes with no callback at
   all (the stream is simply never asked for data again), so watch the write path
   itself: no callback for two seconds while audio keeps arriving means the
   renderer is dead even though it still reports RUNNING. */
void check_progress_locked() {
    AudioState &a = g_audio;
    if (!a.renderer_started) return;
    int64_t t = now_ms();
    if (a.watch_ms == 0) {
        a.watch_ms = t;
        a.watch_calls = a.write_calls.load(std::memory_order_relaxed);
        return;
    }
    if (t - a.watch_ms < 2000) return;
    uint64_t calls = a.write_calls.load(std::memory_order_relaxed);
    uint64_t previous = a.watch_calls;
    a.watch_ms = t;
    a.watch_calls = calls;
    a.stalled_checks++;
    if (calls == previous && a.renderer != nullptr) {
        OH_AudioStream_State st = AUDIOSTREAM_STATE_INVALID;
        OH_AudioRenderer_GetCurrentState(a.renderer, &st);
        OH_LOG_Print(LOG_APP, LOG_WARN, LOG_DOMAIN, LOG_TAG,
                     "audio renderer stalled state=%{public}d calls=%{public}llu, rebuilding",
                     (int) st, (unsigned long long) calls);
        a.restart_requested.store(true, std::memory_order_release);
    }
}

/* Caller must hold g_audio.lock. */
void stop_renderer_locked() {
    AudioState &a = g_audio;
    if (a.renderer != nullptr) {
        OH_AudioRenderer_Stop(a.renderer);
        OH_AudioRenderer_Release(a.renderer);
        a.renderer = nullptr;
    }
    a.renderer_started = false;
    a.restart_requested.store(false, std::memory_order_release);
    /* Keep the PCM ring: the sender is mid-stream and losing a few frames is better
       than a gap. Only the renderer itself is rebuilt. */
}

int start_renderer_locked(int sample_rate, int channels) {
    AudioState &a = g_audio;
    if (a.renderer != nullptr && a.renderer_started && a.sample_rate == sample_rate &&
        a.channels == channels && !a.restart_requested.load(std::memory_order_acquire)) {
        return 0;
    }
    if (a.renderer != nullptr) {
        ++a.restarts;
        OH_AudioStream_State st = AUDIOSTREAM_STATE_INVALID;
        OH_AudioRenderer_GetCurrentState(a.renderer, &st);
        OH_LOG_Print(LOG_APP, LOG_WARN, LOG_DOMAIN, LOG_TAG,
                     "audio renderer restart #%{public}llu state=%{public}d",
                     (unsigned long long) a.restarts, (int) st);
    }
    stop_renderer_locked();
    OH_AudioStreamBuilder *builder = nullptr;
    if (OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER) != AUDIOSTREAM_SUCCESS) return -1;
    OH_AudioStreamBuilder_SetSamplingRate(builder, sample_rate);
    OH_AudioStreamBuilder_SetChannelCount(builder, channels);
    OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
    OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_MOVIE);
    OH_AudioStreamBuilder_SetLatencyMode(builder, AUDIOSTREAM_LATENCY_MODE_FAST);
    OH_AudioStreamBuilder_SetRendererWriteDataCallback(builder, OnWriteData, nullptr);
    OH_AudioStreamBuilder_SetRendererErrorCallback(builder, OnRendererError, nullptr);
    OH_AudioStreamBuilder_SetRendererInterruptCallback(builder, OnInterrupt, nullptr);
    OH_AudioStreamBuilder_SetRendererOutputDeviceChangeCallback(builder, OnOutputDeviceChange, nullptr);
    OH_AudioRenderer *renderer = nullptr;
    if (OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer) != AUDIOSTREAM_SUCCESS) {
        OH_AudioStreamBuilder_Destroy(builder);
        return -1;
    }
    OH_AudioStreamBuilder_Destroy(builder);
    /* Volume may arrive before the first audio packet creates the renderer. */
    OH_AudioStream_Result volume_rc = OH_AudioRenderer_SetVolume(renderer, a.volume_gain);
    if (volume_rc != AUDIOSTREAM_SUCCESS) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, LOG_DOMAIN, LOG_TAG,
                     "audio initial volume failed rc=%{public}d", (int) volume_rc);
        OH_AudioRenderer_Release(renderer);
        return -1;
    }
    if (OH_AudioRenderer_Start(renderer) != AUDIOSTREAM_SUCCESS) {
        OH_AudioRenderer_Release(renderer);
        return -1;
    }
    a.renderer = renderer;
    a.renderer_started = true;
    a.sample_rate = sample_rate;
    a.channels = channels;
    a.write_calls.store(0, std::memory_order_relaxed);
    a.watch_calls = 0;
    a.watch_ms = 0;
    a.restart_requested.store(false, std::memory_order_release);
    { OH_AudioStream_State s0 = AUDIOSTREAM_STATE_INVALID; if (OH_AudioRenderer_GetCurrentState(renderer, &s0) == AUDIOSTREAM_SUCCESS) a.stream_state = (int) s0; }
    OH_AudioRenderer_GetVolume(renderer, &a.stream_volume);
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG,
                 "audio renderer started %{public}d Hz %{public}d ch gain=%{public}.6f state=%{public}d vol=%{public}.3f",
                 sample_rate, channels, a.volume_gain, (int) a.stream_state, a.stream_volume);
    return 0;
}

}  // namespace

extern "C" {

void audio_renderer_push_pcm(const uint8_t *data, size_t len, int sample_rate, int channels) {
    if (data == nullptr || len == 0) return;
    std::lock_guard<std::mutex> g(g_audio.lock);
    start_renderer_locked(sample_rate, channels);
    ring_push(data, len);
    check_progress_locked();
}

void audio_renderer_set_format(int sample_rate, int channels, int samples_per_frame) {
    std::lock_guard<std::mutex> g(g_audio.lock);
    const int rate = sample_rate > 0 ? sample_rate : g_audio.input_rate;
    const int count = channels > 0 ? channels : g_audio.input_channels;
    const int eld_samples = samples_per_frame == 512 ? 512 : 480;
    if (rate == g_audio.input_rate && count == g_audio.input_channels &&
        eld_samples == g_audio.eld_frame_samples) return;
    g_audio.input_rate = rate;
    g_audio.input_channels = count;
    g_audio.eld_frame_samples = eld_samples;
    clear_decoder_locked();
}

/* Compressed frame from AirPlay: ct 1 = PCM, 2 = ALAC, 4/8 = AAC / AAC-ELD. */
void audio_renderer_push_compressed(const uint8_t *data, size_t len, int ct) {
    if (data == nullptr || len == 0) return;
    std::lock_guard<std::mutex> g(g_audio.lock);
    const int sample_rate = g_audio.input_rate;
    const int channels = g_audio.input_channels;
    if (channels != 1 && channels != 2) return;
    if (g_audio.ct != ct) {
        clear_decoder_locked();
        std::lock_guard<std::mutex> consumer(g_audio.ring_consumer);
        g_audio.ring_read.store(g_audio.ring_write.load(), std::memory_order_release);
        g_audio.ct = ct;
    }
    g_audio.frames++;
    if (ct == 2) {
        if (g_audio.alac == nullptr) {
            g_audio.alac = alac_decoder_create(sample_rate, channels);
        }
        if (g_audio.alac == nullptr) return;
        if (len < 8) return;
        /* AirPlay ALAC packets carry a small header before the raw ALAC frame. */
        size_t off = 0;
        if ((data[0] & 0xE0) == 0x00) {
            /* looks like a raw ALAC frame already */
            off = 0;
        } else {
            off = 4;
        }
        int n = alac_decoder_decode(g_audio.alac, data + off, len - off,
                                    g_audio.pcm.data(), kMaxSamplesPerChannel);
        if (n <= 0) return;
        start_renderer_locked(sample_rate, channels);
        ring_push((const uint8_t *) g_audio.pcm.data(),
                  (size_t) n * channels * sizeof(int16_t));
        check_progress_locked();
        return;
    }
    if (ct == 1) {
        /* Raw PCM pass-through. */
        start_renderer_locked(sample_rate, channels);
        ring_push(data, len);
        check_progress_locked();
        return;
    }
    if (ct == 4 || ct == 8) {
        if (g_audio.aac == nullptr) {
            g_audio.aac = aac_raw_decoder_create(ct, sample_rate, channels, ct == 4 ? 1024 : g_audio.eld_frame_samples);
            if (g_audio.aac == nullptr) {
                OH_LOG_Print(LOG_APP, LOG_ERROR, LOG_DOMAIN, LOG_TAG,
                             "AAC ct=%{public}d decoder create failed", ct);
                return;
            }
        }
        int n = aac_raw_decoder_decode(g_audio.aac, data, len, g_audio.pcm.data(),
                                       kMaxSamplesPerChannel);
        if (n <= 0) {
            g_audio.aac_errors++;
            if ((g_audio.aac_errors % 50) == 1) {
                OH_LOG_Print(LOG_APP, LOG_WARN, LOG_DOMAIN, LOG_TAG,
                             "AAC ct=%{public}d decode failed len=%{public}zu errs=%{public}llu",
                             ct, len, (unsigned long long) g_audio.aac_errors);
            }
            return;
        }
        start_renderer_locked(sample_rate, channels);
        ring_push((const uint8_t *) g_audio.pcm.data(),
                  (size_t) n * (size_t) channels * sizeof(int16_t));
        check_progress_locked();
        g_audio.aac_frames++;
        g_audio.aac_samples += (uint64_t) n;
        if ((g_audio.aac_frames % 100) == 1) {
            int peak = 0;
            const int16_t *pp = (const int16_t *) g_audio.pcm.data();
            int total = n * channels;
            for (int i = 0; i < total; i++) {
                int v = pp[i];
                if (v < 0) v = -v;
                if (v > peak) peak = v;
            }
            if (g_audio.renderer != nullptr) {
                { OH_AudioStream_State s0 = AUDIOSTREAM_STATE_INVALID; if (OH_AudioRenderer_GetCurrentState(g_audio.renderer, &s0) == AUDIOSTREAM_SUCCESS) g_audio.stream_state = (int) s0; }
                OH_AudioRenderer_GetVolume(g_audio.renderer, &g_audio.stream_volume);
            }
            OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG,
                         "%{public}s ok frames=%{public}llu samples=%{public}llu spf=%{public}d peak=%{public}d rpeak=%{public}d ring=%{public}d state=%{public}d vol=%{public}.3f restarts=%{public}llu",
                         ct == 8 ? "aac-eld" : "aac-lc", (unsigned long long) g_audio.aac_frames,
                         (unsigned long long) g_audio.aac_samples, n, peak,
                         (int) OH_AudioRenderer_GetPeak(),
                         (int) (g_audio.ring_write.load() - g_audio.ring_read.load()),
                         (int) g_audio.stream_state, g_audio.stream_volume,
                         (unsigned long long) g_audio.restarts);
        }
        return;
    }
    OH_LOG_Print(LOG_APP, LOG_WARN, LOG_DOMAIN, LOG_TAG,
                 "compressed audio ct=%{public}d not supported yet", ct);
}

void audio_renderer_set_volume_db(double volume_db) {
    if (!std::isfinite(volume_db)) return;
    if (volume_db > 0.0) volume_db = 0.0;
    if (volume_db < -144.0) volume_db = -144.0;
    // AirPlay encodes the sender slider in [-30, 0], with -144 for mute.
    // Use its slider fraction for the application gain: HarmonyOS applies the
    // device media volume separately. This makes middle positions usable without
    // boosting PCM above unity or changing the phone/speaker system volume.
    // Keep the original dB value below for GET_PARAMETER and /info readback.
    const float gain = volume_db <= -30.0 ? 0.0f : (float) ((volume_db + 30.0) / 30.0);
    std::lock_guard<std::mutex> g(g_audio.lock);
    float applied = gain;
    if (g_audio.renderer != nullptr) {
        OH_AudioStream_Result rc = OH_AudioRenderer_SetVolume(g_audio.renderer, gain);
        if (rc != AUDIOSTREAM_SUCCESS) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, LOG_DOMAIN, LOG_TAG,
                         "audio volume failed rc=%{public}d", (int) rc);
            return;
        }
        OH_AudioRenderer_GetVolume(g_audio.renderer, &applied);
    }
    g_audio.volume_db = volume_db;
    g_audio.volume_gain = gain;
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG,
                 "AirPlay volume db=%{public}.3f gain=%{public}.6f applied=%{public}.6f renderer=%{public}d",
                 volume_db, gain, applied, g_audio.renderer != nullptr);
}

void audio_renderer_set_enabled(int enabled) {
    std::lock_guard<std::mutex> g(g_audio.lock);
    if (g_audio.playback_enabled.exchange(enabled != 0) && !enabled) {
        std::lock_guard<std::mutex> consumer(g_audio.ring_consumer);
        g_audio.ring_read.store(g_audio.ring_write.load(), std::memory_order_release);
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG,
                 "audio local playback=%{public}s (transport unchanged)", enabled ? "on" : "off");
}

double audio_renderer_get_volume_db(void) {
    std::lock_guard<std::mutex> g(g_audio.lock);
    return g_audio.volume_db;
}

void audio_renderer_flush(void) {
    std::lock_guard<std::mutex> g(g_audio.lock);
    clear_decoder_locked();
    std::lock_guard<std::mutex> consumer(g_audio.ring_consumer);
    g_audio.ring_read.store(g_audio.ring_write.load(std::memory_order_acquire), std::memory_order_release);
}

void audio_renderer_destroy(void) {
    std::lock_guard<std::mutex> g(g_audio.lock);
    if (g_audio.renderer != nullptr) {
        OH_AudioRenderer_Stop(g_audio.renderer);
        OH_AudioRenderer_Release(g_audio.renderer);
        g_audio.renderer = nullptr;
    }
    g_audio.renderer_started = false;
    clear_decoder_locked();
    g_audio.ring_read.store(0);
    g_audio.ring_write.store(0);
}

void audio_renderer_get_stats(uint64_t *pcm_bytes, uint64_t *dropped, int32_t *peak) {
    std::lock_guard<std::mutex> g(g_audio.lock);
    if (pcm_bytes != nullptr) *pcm_bytes = g_audio.pcm_bytes;
    if (dropped != nullptr) *dropped = g_audio.bytes_dropped;
    if (peak != nullptr) *peak = g_audio.peak.load(std::memory_order_relaxed);
}

int32_t OH_AudioRenderer_GetPeak(void) {
    return g_audio.peak.load(std::memory_order_relaxed);
}

}  // extern "C"
