// Host integration test. Link the production Vision 5 audio bridge and ELD
// decoder with libavcodec, libavutil, and the full host FDK-AAC library.
#include "audio.h"
#include "audio_renderer.h"
#include "cast_bridge.h"
#include "aacenc_lib.h"
#include <hilog/log.h>
extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/avutil.h"
}

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using Packet = std::vector<uint8_t>;
using Samples = std::vector<int16_t>;
static std::vector<Samples> playback;
static int flushes;
static cast_audio_format_t format;
static uint64_t expected_pts;

extern "C" int OH_LOG_Print(LogType, LogLevel, unsigned int, const char *, const char *, ...) {
    return 0;
}

void tv_send_audio_flush() { ++flushes; }

void tv_send_pcm(const uint8_t *pcm, int bytes, int rate, int channels, uint64_t pts) {
    assert(rate == format.sample_rate && channels == format.channels);
    assert(pts == expected_pts && bytes == format.spf * channels * (int) sizeof(int16_t));
    playback.emplace_back(format.spf * channels);
    std::memcpy(playback.back().data(), pcm, bytes);
}

// The left/mono channel carries 440 Hz and the right 880 Hz.
static void fill_tones(Samples &input, int frame) {
    for (int i = 0; i < format.spf; ++i) {
        double phase = 2 * std::acos(-1.0) * 440 * (frame * format.spf + i) / format.sample_rate;
        for (int ch = 0; ch < format.channels; ++ch) {
            input[i * format.channels + ch] = (int16_t) (10000 * std::sin(phase * (ch + 1)));
        }
    }
}

// Generate complete raw access units just as the transport delivers them.
static std::vector<Packet> encode_tones() {
    HANDLE_AACENCODER enc = nullptr;
    assert(aacEncOpen(&enc, 0, format.channels) == AACENC_OK);
    auto set = [&](AACENC_PARAM key, int value) {
        assert(aacEncoder_SetParam(enc, key, value) == AACENC_OK);
    };
    set(AACENC_AOT, format.ct == 8 ? AOT_ER_AAC_ELD : AOT_AAC_LC);
    set(AACENC_SAMPLERATE, format.sample_rate);
    set(AACENC_CHANNELMODE, format.channels == 2 ? MODE_2 : MODE_1);
    set(AACENC_BITRATE, 64000 * format.channels);
    set(AACENC_GRANULE_LENGTH, format.spf);
    set(AACENC_TRANSMUX, TT_MP4_RAW);
    assert(aacEncEncode(enc, nullptr, nullptr, nullptr, nullptr) == AACENC_OK);
    AACENC_InfoStruct info{};
    assert(aacEncInfo(enc, &info) == AACENC_OK && (int) info.frameLength == format.spf);
    std::vector<Packet> packets;
    Samples input(format.spf * format.channels);
    Packet output(info.maxOutBufBytes);
    int in_id = IN_AUDIO_DATA, out_id = OUT_BITSTREAM_DATA;
    int in_size = input.size() * sizeof(int16_t), out_size = output.size();
    int sample_size = sizeof(int16_t), byte_size = 1;
    void *in = input.data(), *out = output.data();
    AACENC_BufDesc src{1, &in, &in_id, &in_size, &sample_size};
    AACENC_BufDesc dst{1, &out, &out_id, &out_size, &byte_size};
    for (int frame = 0; frame < 32; ++frame) {
        fill_tones(input, frame);
        AACENC_InArgs args{};
        args.numInSamples = input.size();
        AACENC_OutArgs result{};
        assert(aacEncEncode(enc, &src, &dst, &args, &result) == AACENC_OK);
        if (result.numOutBytes) packets.emplace_back(output.begin(), output.begin() + result.numOutBytes);
    }
    aacEncClose(&enc);
    assert(packets.size() >= 24);
    return packets;
}

static void feed(const std::vector<Packet> &packets, size_t first, size_t end) {
    for (size_t i = first; i < end; ++i) {
        expected_pts = i * uint64_t(format.spf) * 1000000000 / format.sample_rate;
        cast_notify_audio_frame(packets[i].data(), packets[i].size(), format.ct, expected_pts);
    }
}

static void check_tones() {
    // Skip codec priming, then measure pitch in each channel independently.
    for (int ch = 0; ch < format.channels; ++ch) {
        int crossings = 0, previous = 0, count = 0, peak = 0;
        for (size_t i = 8; i < playback.size(); ++i) {
            for (size_t j = ch; j < playback[i].size(); j += format.channels) {
                int sample = playback[i][j];
                if (sample > 0 && previous <= 0) ++crossings;
                previous = sample;
                peak = std::max(peak, std::abs(sample));
                ++count;
            }
        }
        assert(peak > 3000);
        double expected = 440.0 * (ch + 1) * count / format.sample_rate;
        assert(std::abs(crossings - expected) < 2);
    }
}

static Packet encode_alac(const Samples &pcm) {
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_ALAC);
    assert(codec);
    AVCodecContext *enc = avcodec_alloc_context3(codec);
    AVFrame *frame = av_frame_alloc();
    AVPacket *packet = av_packet_alloc();
    assert(enc && frame && packet);
    enc->sample_rate = format.sample_rate;
    enc->sample_fmt = AV_SAMPLE_FMT_S16P;
    av_channel_layout_default(&enc->ch_layout, format.channels);
    assert(avcodec_open2(enc, codec, nullptr) == 0);
    frame->format = enc->sample_fmt;
    frame->sample_rate = enc->sample_rate;
    frame->nb_samples = format.spf;
    assert(av_channel_layout_copy(&frame->ch_layout, &enc->ch_layout) == 0);
    assert(av_frame_get_buffer(frame, 0) == 0);
    for (int ch = 0; ch < format.channels; ++ch) {
        auto *plane = reinterpret_cast<int16_t *>(frame->data[ch]);
        for (int i = 0; i < format.spf; ++i) plane[i] = pcm[i * format.channels + ch];
    }
    assert(avcodec_send_frame(enc, frame) == 0 && avcodec_receive_packet(enc, packet) == 0);
    Packet encoded(packet->data, packet->data + packet->size);
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&enc);
    return encoded;
}

static void check_lossless() {
    std::vector<Samples> original(3, Samples(format.spf * format.channels));
    std::vector<Packet> packets;
    for (int i = 0; i < 3; ++i) {
        fill_tones(original[i], i);
        if (format.ct == 2) {
            packets.push_back(encode_alac(original[i]));
        } else {
            const auto *bytes = reinterpret_cast<const uint8_t *>(original[i].data());
            packets.emplace_back(bytes, bytes + original[i].size() * sizeof(int16_t));
        }
    }
    playback.clear();
    cast_notify_audio_format(&format);
    feed(packets, 0, 1);
    audio_renderer_set_enabled(0);
    feed(packets, 1, 2);
    assert(playback.size() == 1 && playback[0] == original[0]);
    audio_renderer_set_enabled(1);
    feed(packets, 2, 3);
    assert(playback.size() == 2 && playback[1] == original[2]);
    std::printf("PASS: TV %s %d Hz stereo, 352-sample packets, bit-exact PCM before and after mute\n",
                format.ct == 2 ? "ALAC" : "PCM", format.sample_rate);
}

int main() {
    assert((avcodec_version() >> 16) == LIBAVCODEC_VERSION_MAJOR);
    assert((avutil_version() >> 16) == LIBAVUTIL_VERSION_MAJOR);
    for (auto stream : {cast_audio_format_t{8, 480, 44100, 2}, {4, 1024, 48000, 1},
                        {8, 512, 48000, 2}, {4, 1024, 44100, 2}}) {
        format = stream;
        const auto packets = encode_tones();
        int previous_flushes = flushes;
        cast_notify_audio_format(&format);
        assert(flushes == previous_flushes + 1);
        playback.clear();
        feed(packets, 0, packets.size());
        assert(playback.size() == packets.size());
        check_tones();
        const auto uninterrupted = playback;

        cast_notify_audio_flush();
        assert(flushes == previous_flushes + 2);
        playback.clear();
        feed(packets, 0, 8);
        audio_renderer_set_enabled(0);
        assert(flushes == previous_flushes + 3);
        feed(packets, 8, 16);
        assert(playback.size() == 8);
        audio_renderer_set_enabled(1);
        feed(packets, 16, packets.size());
        assert(playback.size() == packets.size() - 8);
        for (size_t i = 0; i < playback.size(); ++i) {
            assert(playback[i] == uninterrupted[i < 8 ? i : i + 8]);
        }
        std::printf("PASS: TV ct=%d %d Hz %d ch %d samples, %zu AAC units, pitch and mute/resume\n",
                    format.ct, format.sample_rate, format.channels, format.spf, packets.size());
    }
    for (auto stream : {cast_audio_format_t{2, 352, 44100, 2}, {1, 352, 48000, 2}}) {
        format = stream;
        check_lossless();
    }
    audio_renderer_destroy();
}
