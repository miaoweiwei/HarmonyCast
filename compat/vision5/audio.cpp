#include "audio.h"
#include "aac_eld_decoder.h"
#include "audio_renderer.h"
#include "cast_bridge.h"

extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/mem.h"
}
#include "aacdecoder_lib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace {
constexpr int max_samples = 4096;
std::mutex lock;
int rate = 44100, channels = 2, spf = 0;
int decoder_type = 0;
double volume_db = 0.0;
float gain = 1.0f;
bool enabled = true;
void *eld = nullptr;
HANDLE_AACDECODER lc = nullptr;
AVCodecContext *alac = nullptr;
AVPacket *packet = nullptr;
AVFrame *frame = nullptr;
std::array<int16_t, max_samples * 2> pcm;
uint64_t failures = 0;

void clear_decoders() {
    aac_eld_decoder_destroy(eld);
    eld = nullptr;
    if (lc) aacDecoder_Close(lc);
    lc = nullptr;
    avcodec_free_context(&alac);
    av_frame_free(&frame);
    av_packet_free(&packet);
    decoder_type = 0;
    failures = 0;
}

bool open_alac() {
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_ALAC);
    alac = codec ? avcodec_alloc_context3(codec) : nullptr;
    frame = av_frame_alloc();
    packet = av_packet_alloc();
    if (!alac || !frame || !packet) return false;

    // AirTunes ALAC config atom, with negotiated frame length and 16-bit output.
    uint8_t cookie[36] = {0,0,0,36,'a','l','a','c',0,0,0,0,0,0,0,0,
                          0,16,40,10,14,0,0,255,0,0,0,0,0,0,0,0,0,0,0,0};
    AV_WB32(cookie + 12, spf > 0 ? spf : 352);
    cookie[21] = channels;
    AV_WB32(cookie + 32, rate);
    alac->extradata = static_cast<uint8_t *>(av_mallocz(sizeof(cookie) + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!alac->extradata) return false;
    std::memcpy(alac->extradata, cookie, sizeof(cookie));
    alac->extradata_size = sizeof(cookie);
    return avcodec_open2(alac, codec, nullptr) == 0;
}

bool open_decoder(int type) {
    if (type == 1) return true;
    if (type == 2) return open_alac();
    if (type == 8) {
        eld = aac_eld_decoder_create(rate, channels, spf == 512 ? 512 : 480);
        return eld != nullptr;
    }
    if (type != 4) return false;
    lc = aacDecoder_Open(TT_MP4_RAW, 1);
    if (!lc) return false;
    // MPEG-4 AudioSpecificConfig: AAC-LC, frequency index, channel configuration.
    unsigned freq_index = rate == 48000 ? 3 : 4;
    UCHAR asc[] = {static_cast<UCHAR>(0x10 | (freq_index >> 1)),
                   static_cast<UCHAR>(((freq_index & 1) << 7) | (channels << 3))};
    UCHAR *config = asc;
    UINT length = sizeof(asc);
    return aacDecoder_ConfigRaw(lc, &config, &length) == AAC_DEC_OK;
}

int decode(const uint8_t *data, int bytes, int type) {
    if (type == 1) {
        if (bytes > static_cast<int>(pcm.size() * sizeof(int16_t)) || bytes % (2 * channels)) return 0;
        std::memcpy(pcm.data(), data, bytes);
        return bytes / (2 * channels);
    }
    if (type == 8) return aac_eld_decoder_decode(eld, data, bytes, pcm.data(), max_samples);
    if (type == 4) {
        UCHAR *input = const_cast<UCHAR *>(data);
        UINT input_size = bytes, valid = input_size;
        if (aacDecoder_Fill(lc, &input, &input_size, &valid) != AAC_DEC_OK || valid) return 0;
        if (aacDecoder_DecodeFrame(lc, pcm.data(), pcm.size(), 0) != AAC_DEC_OK) return 0;
        CStreamInfo *info = aacDecoder_GetStreamInfo(lc);
        return info && info->numChannels == channels && info->sampleRate == rate ? info->frameSize : 0;
    }

    av_packet_unref(packet);
    av_frame_unref(frame);
    if (av_new_packet(packet, bytes) < 0) return 0;
    std::memcpy(packet->data, data, bytes);
    if (avcodec_send_packet(alac, packet) < 0 || avcodec_receive_frame(alac, frame) < 0 ||
        frame->format != AV_SAMPLE_FMT_S16P || frame->ch_layout.nb_channels != channels ||
        frame->nb_samples <= 0 || frame->nb_samples > max_samples) return 0;
    for (int c = 0; c < channels; c++) {
        const auto *plane = reinterpret_cast<const int16_t *>(frame->data[c]);
        for (int i = 0; i < frame->nb_samples; i++) pcm[i * channels + c] = plane[i];
    }
    return frame->nb_samples;
}
}

extern "C" void cast_notify_audio_format(const cast_audio_format_t *format) {
    if (!format) return;
    std::lock_guard<std::mutex> guard(lock);
    clear_decoders();
    rate = format->sample_rate == 48000 ? 48000 : 44100;
    channels = format->channels == 1 ? 1 : 2;
    spf = format->spf > 0 && format->spf <= max_samples ? format->spf : 0;
    tv_send_audio_flush();
}

extern "C" void cast_notify_audio_frame(const unsigned char *data, int bytes, int type, uint64_t pts_ns) {
    if (!data || bytes < 1 || bytes > 65536 || (type != 1 && type != 2 && type != 4 && type != 8)) return;
    std::lock_guard<std::mutex> guard(lock);
    if (decoder_type != type) {
        clear_decoders();
        if (!open_decoder(type)) {
            clear_decoders();
            return;
        }
        decoder_type = type;
        std::fprintf(stderr, "TV audio codec=%d Hz=%d channels=%d spf=%d\n", type, rate, channels, spf);
    }
    int samples = decode(data, bytes, type);
    if (samples <= 0 || samples > max_samples) {
        if (++failures % 128 == 1) std::fprintf(stderr, "TV audio decode failed ct=%d bytes=%d\n", type, bytes);
        return;
    }
    // Decode while muted to retain AAC overlap history and resume at the live edge.
    if (!enabled || gain <= 0.0f) return;
    if (gain < 1.0f) {
        for (int i = 0; i < samples * channels; i++) pcm[i] = static_cast<int16_t>(pcm[i] * gain);
    }
    tv_send_pcm(reinterpret_cast<const uint8_t *>(pcm.data()), samples * channels * 2, rate, channels, pts_ns);
}

extern "C" void cast_notify_audio_volume(double db) {
    if (!std::isfinite(db)) return;
    std::lock_guard<std::mutex> guard(lock);
    volume_db = std::clamp(db, -144.0, 0.0);
    gain = static_cast<float>(std::max(0.0, (volume_db + 30.0) / 30.0));
    if (gain == 0) tv_send_audio_flush();
}

extern "C" double audio_renderer_get_volume_db() {
    std::lock_guard<std::mutex> guard(lock);
    return volume_db;
}

extern "C" void audio_renderer_set_enabled(int on) {
    std::lock_guard<std::mutex> guard(lock);
    enabled = on != 0;
    if (!enabled) tv_send_audio_flush();
}

extern "C" void cast_notify_audio_flush() {
    std::lock_guard<std::mutex> guard(lock);
    clear_decoders();
    tv_send_audio_flush();
}

extern "C" void audio_renderer_destroy() {
    cast_notify_audio_flush();
}
