// Host regression of the real PCM callback; codec/hardware behavior needs a device.
// Build on macOS with the OHOS SDK headers and -Wl,-dead_strip (see README).
#include <cassert>
#include <cstdio>
#include <limits>
#include "../entry/src/main/cpp/audio_renderer.cpp"

static float fake_volume = 1.0f;
extern "C" int OH_LOG_Print(LogType, LogLevel, unsigned int, const char *, const char *, ...) {
    return 0;
}
extern "C" OH_AudioStream_Result OH_AudioRenderer_SetVolume(OH_AudioRenderer *, float volume) {
    fake_volume = volume;
    return AUDIOSTREAM_SUCCESS;
}
extern "C" OH_AudioStream_Result OH_AudioRenderer_GetVolume(OH_AudioRenderer *, float *volume) {
    *volume = fake_volume;
    return AUDIOSTREAM_SUCCESS;
}

int main() {
    const int16_t before[] = {1000, -1000, 2000, -2000};
    const int16_t after[] = {3000, -3000, 4000, -4000};
    int16_t out[4];
    auto drain_silence = [&]() {
        for (auto &v : out) v = 123;
        assert(OnWriteData(nullptr, nullptr, out, sizeof(out)) == AUDIO_DATA_CALLBACK_RESULT_VALID);
        for (auto v : out) assert(v == 0);
        assert(OH_AudioRenderer_GetPeak() == 0);
        assert(ring_used() == 0);
    };

    // Off before the first stream: consume PCM, output silence, preserve volume.
    audio_renderer_set_enabled(0);
    audio_renderer_set_volume_db(-12);
    ring_push(reinterpret_cast<const uint8_t *>(before), sizeof(before));
    drain_silence();
    assert(audio_renderer_get_volume_db() == -12);
    assert(g_audio.renderer == nullptr);

    // A remote volume change must not bypass the local mute on an active stream.
    int marker = 0;
    auto *existing = reinterpret_cast<OH_AudioRenderer *>(&marker);
    g_audio.renderer = existing;
    audio_renderer_set_volume_db(-6);
    assert(std::abs(fake_volume - 0.8f) < 1e-6);
    ring_push(reinterpret_cast<const uint8_t *>(before), sizeof(before));
    drain_silence();

    // Re-enable with an empty ring: never replay the audio consumed while off.
    audio_renderer_set_enabled(1);
    drain_silence();
    ring_push(reinterpret_cast<const uint8_t *>(after), sizeof(after));
    OnWriteData(nullptr, nullptr, out, sizeof(out));
    assert(std::memcmp(out, after, sizeof(out)) == 0);
    assert(OH_AudioRenderer_GetPeak() == 4000);
    assert(audio_renderer_get_volume_db() == -6);
    assert(g_audio.renderer == existing);
    assert(!g_audio.restart_requested.load());

    // Off again after playback must also drain a packet already in the ring.
    ring_push(reinterpret_cast<const uint8_t *>(after), sizeof(after));
    audio_renderer_set_enabled(0);
    drain_silence();
    assert(g_audio.write_calls.load() == 5);
    assert(g_audio.renderer == existing);

    // A short mute can end before the device's next pull (e.g. during a route change).
    audio_renderer_set_enabled(1);
    ring_push(reinterpret_cast<const uint8_t *>(before), sizeof(before));
    audio_renderer_set_enabled(0);
    ring_push(reinterpret_cast<const uint8_t *>(before), sizeof(before));
    audio_renderer_set_enabled(1);
    ring_push(reinterpret_cast<const uint8_t *>(after), sizeof(after));
    OnWriteData(nullptr, nullptr, out, sizeof(out));
    assert(std::memcmp(out, after, sizeof(out)) == 0);
    assert(ring_used() == 0);

    // 125 ms at 44.1 kHz is a fractional stereo frame. Trimming a startup
    // burst must keep a left sample first and its matching right sample second.
    std::vector<int16_t> burst(480 * 2);
    for (size_t i = 0; i < burst.size(); i += 2) {
        burst[i] = 1200;
        burst[i + 1] = -800;
    }
    for (int i = 0; i < 40; ++i) {
        ring_push(reinterpret_cast<const uint8_t *>(burst.data()), burst.size() * sizeof(int16_t));
    }
    assert(ring_used() < 40 * burst.size() * sizeof(int16_t));
    OnWriteData(nullptr, nullptr, out, sizeof(out));
    assert(std::memcmp(out, burst.data(), sizeof(out)) == 0);
    // Receiver calibration follows the Mac slider, never amplifies above unity,
    // and keeps protocol readback in the original dB units.
    const struct { double db; float gain; } volumes[] = {
        {-200, 0}, {-144, 0}, {-60, 0}, {-30, 0}, {-28.125, 0.0625f},
        {-24, 0.2f}, {-19.875, 0.3375f}, {-18.75, 0.375f}, {-15, 0.5f},
        {-12, 0.6f}, {-6, 0.8f}, {-1, 29.0f / 30.0f}, {0, 1}, {3, 1}
    };
    float previous = 0;
    for (const auto &test : volumes) {
        audio_renderer_set_volume_db(test.db);
        assert(std::abs(fake_volume - test.gain) < 1e-6);
        assert(fake_volume >= previous && fake_volume >= 0 && fake_volume <= 1);
        assert(audio_renderer_get_volume_db() == std::max(-144.0, std::min(0.0, test.db)));
        previous = fake_volume;
    }
    audio_renderer_set_volume_db(-15);
    for (double invalid : {std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity()}) {
        audio_renderer_set_volume_db(invalid);
        assert(std::abs(fake_volume - 0.5f) < 1e-6);
        assert(audio_renderer_get_volume_db() == -15);
    }
    g_audio.renderer = nullptr;
    std::puts("PASS: local mute drains PCM, preserves volume and renderer, and resumes fresh audio");
    std::puts("PASS: quick mute/unmute drops stale audio and 44.1 kHz backlog trim preserves stereo order");
    std::puts("PASS: 14 gain-curve cases, monotonic bounds, raw dB readback and nonfinite rejection");
}
