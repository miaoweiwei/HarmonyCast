// Real raw AAC encoder, phone decoder and PCM pull callback; only the audio device is replaced.
#include "audio_renderer.h"
#include "aacenc_lib.h"
#include <hilog/log.h>
#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

static OH_AudioRenderer_OnWriteDataCallback pull;
static int rate, channels;
static int device;

extern "C" {
int OH_LOG_Print(LogType, LogLevel, unsigned int, const char *, const char *, ...) { return 0; }
OH_AudioStream_Result OH_AudioStreamBuilder_Create(OH_AudioStreamBuilder **b, OH_AudioStream_Type) {
    *b = reinterpret_cast<OH_AudioStreamBuilder *>(&device);
    return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetSamplingRate(OH_AudioStreamBuilder *, int value) {
    rate = value;
    return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetChannelCount(OH_AudioStreamBuilder *, int value) {
    channels = value;
    return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioStreamBuilder_SetRendererWriteDataCallback(OH_AudioStreamBuilder *,
    OH_AudioRenderer_OnWriteDataCallback cb, void *) {
    pull = cb;
    return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioStreamBuilder_GenerateRenderer(OH_AudioStreamBuilder *, OH_AudioRenderer **r) {
    *r = reinterpret_cast<OH_AudioRenderer *>(&device);
    return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_GetVolume(OH_AudioRenderer *, float *value) {
    *value = 1;
    return AUDIOSTREAM_SUCCESS;
}
OH_AudioStream_Result OH_AudioRenderer_GetCurrentState(OH_AudioRenderer *, OH_AudioStream_State *state) {
    *state = AUDIOSTREAM_STATE_RUNNING;
    return AUDIOSTREAM_SUCCESS;
}
#define DEVICE_OK(name, ...) OH_AudioStream_Result name(__VA_ARGS__) { return AUDIOSTREAM_SUCCESS; }
DEVICE_OK(OH_AudioStreamBuilder_Destroy, OH_AudioStreamBuilder *)
DEVICE_OK(OH_AudioStreamBuilder_SetSampleFormat, OH_AudioStreamBuilder *, OH_AudioStream_SampleFormat)
DEVICE_OK(OH_AudioStreamBuilder_SetEncodingType, OH_AudioStreamBuilder *, OH_AudioStream_EncodingType)
DEVICE_OK(OH_AudioStreamBuilder_SetLatencyMode, OH_AudioStreamBuilder *, OH_AudioStream_LatencyMode)
DEVICE_OK(OH_AudioStreamBuilder_SetRendererInfo, OH_AudioStreamBuilder *, OH_AudioStream_Usage)
DEVICE_OK(OH_AudioStreamBuilder_SetRendererErrorCallback, OH_AudioStreamBuilder *, OH_AudioRenderer_OnErrorCallback, void *)
DEVICE_OK(OH_AudioStreamBuilder_SetRendererInterruptCallback, OH_AudioStreamBuilder *, OH_AudioRenderer_OnInterruptCallback, void *)
DEVICE_OK(OH_AudioStreamBuilder_SetRendererOutputDeviceChangeCallback, OH_AudioStreamBuilder *, OH_AudioRenderer_OutputDeviceChangeCallback, void *)
DEVICE_OK(OH_AudioRenderer_SetVolume, OH_AudioRenderer *, float)
DEVICE_OK(OH_AudioRenderer_Start, OH_AudioRenderer *)
DEVICE_OK(OH_AudioRenderer_Stop, OH_AudioRenderer *)
DEVICE_OK(OH_AudioRenderer_Release, OH_AudioRenderer *)
#undef DEVICE_OK
}

static void check_stream(int ct, int stream_rate, int stream_channels, int announced_samples = 0) {
    HANDLE_AACENCODER enc = nullptr;
    assert(aacEncOpen(&enc, 0, stream_channels) == AACENC_OK);
    auto set = [&](AACENC_PARAM key, int value) { assert(aacEncoder_SetParam(enc, key, value) == AACENC_OK); };
    set(AACENC_AOT, ct == 4 ? AOT_AAC_LC : AOT_ER_AAC_ELD);
    set(AACENC_SAMPLERATE, stream_rate);
    set(AACENC_CHANNELMODE, stream_channels == 1 ? MODE_1 : MODE_2);
    set(AACENC_BITRATE, 64000 * stream_channels);
    const int frame_samples = announced_samples ? announced_samples : (ct == 4 ? 1024 : 480);
    set(AACENC_GRANULE_LENGTH, frame_samples);
    set(AACENC_TRANSMUX, TT_MP4_RAW);
    assert(aacEncEncode(enc, nullptr, nullptr, nullptr, nullptr) == AACENC_OK);
    AACENC_InfoStruct info{};
    assert(aacEncInfo(enc, &info) == AACENC_OK);

    std::vector<int16_t> input(info.frameLength * stream_channels), output(input.size());
    std::vector<uint8_t> packet(info.maxOutBufBytes);
    int input_kind = IN_AUDIO_DATA, output_kind = OUT_BITSTREAM_DATA;
    int sample_bytes = sizeof(int16_t), byte = 1;
    int input_size = input.size() * sample_bytes, capacity = packet.size();
    void *raw = input.data(), *encoded = packet.data();
    AACENC_BufDesc src{1, &raw, &input_kind, &input_size, &sample_bytes};
    AACENC_BufDesc dst{1, &encoded, &output_kind, &capacity, &byte};
    int crossings[2]{}, last[2]{}, measured_samples = 0;
    uint64_t before = 0, after = 0;
    audio_renderer_set_format(stream_rate, stream_channels, announced_samples);
    for (int frame = 0; frame < 32; ++frame) {
        for (int i = 0; i < static_cast<int>(info.frameLength); ++i) {
            for (int ch = 0; ch < stream_channels; ++ch) {
                double cycles = (frame * info.frameLength + i) * (440.0 * (ch + 1)) / stream_rate;
                input[i * stream_channels + ch] = static_cast<int16_t>(10000 * std::sin(2 * std::acos(-1.0) * cycles));
            }
        }
        AACENC_InArgs args{};
        args.numInSamples = input.size();
        AACENC_OutArgs result{};
        assert(aacEncEncode(enc, &src, &dst, &args, &result) == AACENC_OK);
        if (!result.numOutBytes) continue;
        if (frame == 3) audio_renderer_set_enabled(0);
        if (frame == 6) audio_renderer_set_enabled(1);
        audio_renderer_get_stats(&before, nullptr, nullptr);
        audio_renderer_push_compressed(packet.data(), result.numOutBytes, ct);
        audio_renderer_get_stats(&after, nullptr, nullptr);
        assert(after - before == static_cast<uint64_t>(input_size) && "decoded access unit must reach phone PCM queue");
        assert(pull && rate == stream_rate && channels == stream_channels);
        assert(pull(nullptr, nullptr, output.data(), input_size) == AUDIO_DATA_CALLBACK_RESULT_VALID);
        if (frame >= 3 && frame < 6) {
            assert(std::all_of(output.begin(), output.end(), [](int16_t sample) { return sample == 0; }));
        }
        if (frame < 8) continue;  // Allow for encoder/decoder priming.
        for (int i = 0; i < static_cast<int>(info.frameLength); ++i) {
            for (int ch = 0; ch < stream_channels; ++ch) {
                int sample = output[i * stream_channels + ch];
                if (last[ch] <= 0 && sample > 0) ++crossings[ch];
                last[ch] = sample;
            }
        }
        measured_samples += info.frameLength;
    }
    assert(measured_samples >= 16 * info.frameLength);
    for (int ch = 0; ch < stream_channels; ++ch) {
        double expected = 440.0 * (ch + 1) * measured_samples / stream_rate;
        assert(std::abs(crossings[ch] - expected) < 2);
    }
    aacEncClose(&enc);
    std::printf("PASS phone ct=%d, %d Hz, %d channels, %d samples/frame: PCM length, channel order and pitch\n",
                ct, rate, channels, frame_samples);
}

int main() {
    check_stream(4, 44100, 2);
    check_stream(4, 44100, 1);
    check_stream(4, 48000, 2);
    check_stream(8, 44100, 2);
    check_stream(8, 44100, 2, 512);
    check_stream(8, 44100, 2, 480);
    audio_renderer_destroy();
    check_stream(4, 44100, 2);
    audio_renderer_destroy();
}
