/* HarmonyCast - HarmonyOS AirPlay receiver
 * Video path: AirPlay mirroring NAL units -> OH_VideoDecoder -> XComponent surface.
 * GPL-3.0-or-later
 */

#include "video_decoder.h"

#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

#include <hilog/log.h>
#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcodec_videodecoder.h>
#include <multimedia/player_framework/native_avformat.h>
#include <native_window/external_window.h>

namespace {

constexpr const char *kMimeH264 = "video/avc";
constexpr const char *kMimeH265 = "video/hevc";
constexpr uint32_t kLogDomain = 0x0001;
constexpr const char *kLogTag = "HarmonyCast";

struct PendingNal {
    int64_t pts = 0;
    bool cfg = false;
    std::vector<unsigned char> data;
};

struct InBuf {
    uint32_t index = 0;
    OH_AVBuffer *buf = nullptr;
};

struct DecoderState {
    std::mutex lock;
    std::mutex qlock;
    std::mutex output_lock;
    std::deque<PendingNal> pending;
    std::deque<InBuf> free_in;
    OH_AVCodec *codec = nullptr;
    OHNativeWindow *window = nullptr;
    bool window_owned = false;
    int width = 0;
    int height = 0;
    std::atomic<uint64_t> picture_size{0};
    int fps = 60;
    int is_h265 = 0;
    bool configured = false;
    bool started = false;
    bool paused = false;
    bool want_idr = true;
    int64_t pts_base_us = -1;
    std::atomic<int64_t> decoded_frames{0};
    int64_t push_ok = 0;
    int64_t push_again = 0;
    int64_t push_err = 0;
    int64_t submit_in = 0;
};

DecoderState g_vd;

void log_i(const char *msg) {
    OH_LOG_Print(LOG_APP, LOG_INFO, kLogDomain, kLogTag, "%{public}s", msg);
}

void log_e(const char *msg) {
    OH_LOG_Print(LOG_APP, LOG_ERROR, kLogDomain, kLogTag, "%{public}s", msg);
}

void render_output_locked(OH_AVCodec *codec, uint32_t index) {
    OH_AVErrCode rc = OH_VideoDecoder_RenderOutputBuffer(codec, index);
    if (rc != AV_ERR_OK) {
        OH_VideoDecoder_FreeOutputBuffer(codec, index);
        return;
    }
    g_vd.decoded_frames++;
}

void on_error(OH_AVCodec *codec, int32_t error_code, void *user_data) {
    (void) codec;
    (void) user_data;
    OH_LOG_Print(LOG_APP, LOG_ERROR, kLogDomain, kLogTag,
                 "video decoder error %{public}d", error_code);
}

void on_stream_changed(OH_AVCodec *codec, OH_AVFormat *format, void *user_data) {
    (void) user_data;
    std::lock_guard<std::mutex> output(g_vd.output_lock);
    if (codec != g_vd.codec) return;
    int32_t w = 0, h = 0, buffer_w = 0, buffer_h = 0;
    int32_t left = -1, right = -1, top = -1, bottom = -1;
    if (format != nullptr) {
        OH_AVFormat_GetIntValue(format, OH_MD_KEY_WIDTH, &buffer_w);
        OH_AVFormat_GetIntValue(format, OH_MD_KEY_HEIGHT, &buffer_h);
        OH_AVFormat_GetIntValue(format, OH_MD_KEY_VIDEO_PIC_WIDTH, &w);
        OH_AVFormat_GetIntValue(format, OH_MD_KEY_VIDEO_PIC_HEIGHT, &h);
        bool crop = OH_AVFormat_GetIntValue(format, OH_MD_KEY_VIDEO_CROP_LEFT, &left) &&
            OH_AVFormat_GetIntValue(format, OH_MD_KEY_VIDEO_CROP_RIGHT, &right) &&
            OH_AVFormat_GetIntValue(format, OH_MD_KEY_VIDEO_CROP_TOP, &top) &&
            OH_AVFormat_GetIntValue(format, OH_MD_KEY_VIDEO_CROP_BOTTOM, &bottom);
        if ((w <= 0 || h <= 0) && crop && left >= 0 && top >= 0 &&
            right >= left && bottom >= top && right - left < 65535 && bottom - top < 65535) {
            w = right - left + 1;
            h = bottom - top + 1;
        }
    }
    // WIDTH/HEIGHT may include hardware padding. Only publish a visible pair,
    // independently of the decoder allocation hints.
    uint64_t size = w > 0 && h > 0 ? ((uint64_t) (uint32_t) w << 32) | (uint32_t) h : 0;
    g_vd.picture_size.store(size, std::memory_order_relaxed);
    OH_LOG_Print(LOG_APP, LOG_INFO, kLogDomain, kLogTag,
                 "video picture=%{public}dx%{public}d buffer=%{public}dx%{public}d crop=[%{public}d,%{public}d,%{public}d,%{public}d]",
                 w, h, buffer_w, buffer_h, left, top, right, bottom);
}

/* Assumes g_vd.qlock is held: pairs cached free input buffers with queued NALs. */
void pump_input_locked() {
    while (!g_vd.paused && !g_vd.free_in.empty() && !g_vd.pending.empty()) {
        InBuf ib = g_vd.free_in.front();
        g_vd.free_in.pop_front();
        PendingNal nal = std::move(g_vd.pending.front());
        g_vd.pending.pop_front();
        int len = static_cast<int>(nal.data.size());
        uint8_t *addr = OH_AVBuffer_GetAddr(ib.buf);
        int32_t capacity = OH_AVBuffer_GetCapacity(ib.buf);
        if (addr == nullptr || capacity < len) {
            g_vd.push_err++;
            continue;
        }
        std::memcpy(addr, nal.data.data(), static_cast<size_t>(len));
        OH_AVCodecBufferAttr attr;
        std::memset(&attr, 0, sizeof(attr));
        attr.pts = nal.pts;
        attr.size = len;
        attr.offset = 0;
        attr.flags = nal.cfg ? AVCODEC_BUFFER_FLAGS_CODEC_DATA : AVCODEC_BUFFER_FLAGS_NONE;
        if (OH_AVBuffer_SetBufferAttr(ib.buf, &attr) != AV_ERR_OK) {
            g_vd.push_err++;
            continue;
        }
        if (OH_VideoDecoder_PushInputBuffer(g_vd.codec, ib.index) != AV_ERR_OK) {
            g_vd.push_err++;
            continue;
        }
        g_vd.push_ok++;
    }
}

void on_need_input_buffer(OH_AVCodec *codec, uint32_t index, OH_AVBuffer *buffer,
                          void *user_data) {
    (void) user_data;
    if (buffer == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> qguard(g_vd.qlock);
    if (codec != g_vd.codec) return;
    g_vd.free_in.push_back(InBuf{index, buffer});
    if (g_vd.free_in.size() > 32) {
        g_vd.free_in.pop_front();
    }
    pump_input_locked();
}

void on_new_output_buffer(OH_AVCodec *codec, uint32_t index, OH_AVBuffer *buffer,
                          void *user_data) {
    (void) buffer;
    (void) user_data;
    std::lock_guard<std::mutex> guard(g_vd.output_lock);
    if (codec != g_vd.codec) return;
    render_output_locked(codec, index);
}

void destroy_codec_locked() {
    OH_AVCodec *retiring = g_vd.codec;
    {
        // Public operations hold lock. Let current callbacks finish, then retire
        // the handle before Stop or Destroy can wait for further callbacks.
        std::scoped_lock callbacks(g_vd.qlock, g_vd.output_lock);
        g_vd.codec = nullptr;
        g_vd.free_in.clear();
        g_vd.pending.clear();
        g_vd.paused = false;
    }
    if (retiring != nullptr) {
        if (g_vd.started) {
            OH_VideoDecoder_Stop(retiring);
        }
        OH_VideoDecoder_Destroy(retiring);
    }
    g_vd.picture_size.store(0, std::memory_order_relaxed);
    g_vd.configured = false;
    g_vd.started = false;
    g_vd.want_idr = true;
    g_vd.pts_base_us = -1;
}

int create_codec_locked() {
    destroy_codec_locked();
    if (g_vd.window == nullptr) {
        log_e("no surface attached yet");
        return -1;
    }
    const char *mime = g_vd.is_h265 ? kMimeH265 : kMimeH264;
    OH_AVCodec *codec = OH_VideoDecoder_CreateByMime(mime);
    if (codec == nullptr) {
        log_e("OH_VideoDecoder_CreateByMime failed");
        return -1;
    }
    {
        std::scoped_lock callbacks(g_vd.qlock, g_vd.output_lock);
        g_vd.codec = codec;
    }
    OH_AVCodecCallback callbacks;
    callbacks.onError = on_error;
    callbacks.onStreamChanged = on_stream_changed;
    callbacks.onNeedInputBuffer = on_need_input_buffer;
    callbacks.onNewOutputBuffer = on_new_output_buffer;
    OH_AVErrCode rc = OH_VideoDecoder_RegisterCallback(codec, callbacks, nullptr);
    if (rc != AV_ERR_OK) {
        log_e("RegisterCallback failed");
        destroy_codec_locked();
        return -1;
    }
    OH_AVFormat *format = OH_AVFormat_CreateVideoFormat(
        mime, g_vd.width > 0 ? g_vd.width : 1920, g_vd.height > 0 ? g_vd.height : 1080);
    if (format == nullptr) {
        destroy_codec_locked();
        return -1;
    }
    OH_AVFormat_SetIntValue(format, OH_MD_KEY_PIXEL_FORMAT, AV_PIXEL_FORMAT_SURFACE_FORMAT);
    OH_AVFormat_SetIntValue(format, OH_MD_KEY_FRAME_RATE, g_vd.fps > 0 ? g_vd.fps : 60);
    OH_AVFormat_SetIntValue(format, OH_MD_KEY_VIDEO_ENABLE_LOW_LATENCY, 1);
    rc = OH_VideoDecoder_Configure(codec, format);
    OH_AVFormat_Destroy(format);
    if (rc != AV_ERR_OK) {
        log_e("Configure failed");
        destroy_codec_locked();
        return -1;
    }
    rc = OH_VideoDecoder_SetSurface(codec, g_vd.window);
    if (rc != AV_ERR_OK) {
        log_e("SetSurface failed");
        destroy_codec_locked();
        return -1;
    }
    rc = OH_VideoDecoder_Prepare(codec);
    if (rc != AV_ERR_OK) {
        log_e("Prepare failed");
        destroy_codec_locked();
        return -1;
    }
    rc = OH_VideoDecoder_Start(codec);
    if (rc != AV_ERR_OK) {
        log_e("Start failed");
        destroy_codec_locked();
        return -1;
    }
    g_vd.configured = true;
    g_vd.started = true;
    log_i("video decoder started");
    return 0;
}

int nal_off(const unsigned char *data, int len) {
    if (len >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1) {
        return 4;
    }
    if (len >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1) {
        return 3;
    }
    return 0;
}

bool is_keyframe(const unsigned char *data, int len, int is_h265) {
    if (data == nullptr || len <= 0) {
        return false;
    }
    int o = nal_off(data, len);
    if (o >= len) {
        return false;
    }
    if (!is_h265) {
        int t = data[o] & 0x1f;
        return t == 5 || t == 7;
    }
    int t = (data[o] >> 1) & 0x3f;
    return (t >= 16 && t <= 21) || t == 32 || t == 33;
}

int fail_log_slot() {
    static int n = 0;
    return n++;
}

int push_nal_locked(const unsigned char *data, int len, int64_t pts_us) {
    uint32_t index = 0;
    OH_AVErrCode rc = OH_VideoDecoder_QueryInputBuffer(g_vd.codec, &index, 0);
    if (rc == AV_ERR_TRY_AGAIN_LATER) {
        return -2;
    }
    if (rc != AV_ERR_OK) {
        if (fail_log_slot() < 6) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, kLogDomain, kLogTag, "vdec query rc=%{public}d", (int) rc);
        }
        return -1;
    }
    OH_AVBuffer *buffer = OH_VideoDecoder_GetInputBuffer(g_vd.codec, index);
    if (buffer == nullptr) {
        if (fail_log_slot() < 6) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, kLogDomain, kLogTag, "vdec null input buffer");
        }
        return -1;
    }
    uint8_t *addr = OH_AVBuffer_GetAddr(buffer);
    int32_t capacity = OH_AVBuffer_GetCapacity(buffer);
    if (addr == nullptr || capacity < len) {
        if (fail_log_slot() < 6) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, kLogDomain, kLogTag,
                         "vdec cap=%{public}d len=%{public}d addr=%{public}d",
                         capacity, len, addr == nullptr ? 0 : 1);
        }
        return -1;
    }
    std::memcpy(addr, data, static_cast<size_t>(len));
    OH_AVCodecBufferAttr attr;
    std::memset(&attr, 0, sizeof(attr));
    attr.pts = pts_us;
    attr.size = len;
    attr.offset = 0;
    int no = nal_off(data, len);
    int hdr = (no < len) ? data[no] : 0;
    int nt = g_vd.is_h265 ? ((hdr >> 1) & 0x3f) : (hdr & 0x1f);
    bool codec_cfg = g_vd.is_h265 ? (nt == 32 || nt == 33 || nt == 34) : (nt == 7 || nt == 8);
    attr.flags = codec_cfg ? AVCODEC_BUFFER_FLAGS_CODEC_DATA : AVCODEC_BUFFER_FLAGS_NONE;
    rc = OH_AVBuffer_SetBufferAttr(buffer, &attr);
    if (rc != AV_ERR_OK) {
        if (fail_log_slot() < 6) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, kLogDomain, kLogTag, "vdec setattr rc=%{public}d", (int) rc);
        }
        return -1;
    }
    rc = OH_VideoDecoder_PushInputBuffer(g_vd.codec, index);
    if (rc != AV_ERR_OK) {
        if (fail_log_slot() < 6) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, kLogDomain, kLogTag, "vdec push rc=%{public}d", (int) rc);
        }
        return -1;
    }
    return 0;
}

}  // namespace

/* --------------------------------------------------------------- public API */

extern "C" int video_decoder_set_surface(void *native_window) {
    if (native_window == nullptr) {
        return -1;
    }
    std::lock_guard<std::mutex> guard(g_vd.lock);
    if (g_vd.window != nullptr && g_vd.window_owned) {
        OH_NativeWindow_DestroyNativeWindow(g_vd.window);
    }
    g_vd.window = static_cast<OHNativeWindow *>(native_window);
    g_vd.window_owned = false;
    if (g_vd.configured) {
        return create_codec_locked();
    }
    return 0;
}

extern "C" int video_decoder_attach_surface_id(uint64_t surface_id) {
    OHNativeWindow *window = nullptr;
    int32_t rc = OH_NativeWindow_CreateNativeWindowFromSurfaceId(surface_id, &window);
    if (rc != 0 || window == nullptr) {
        log_e("CreateNativeWindowFromSurfaceId failed");
        return -1;
    }
    std::lock_guard<std::mutex> guard(g_vd.lock);
    if (g_vd.window != nullptr && g_vd.window_owned) {
        OH_NativeWindow_DestroyNativeWindow(g_vd.window);
    }
    g_vd.window = window;
    g_vd.window_owned = true;
    /* Letterbox the decoded frame inside the surface instead of drawing it 1:1 in the top-left corner. */
    int32_t scale_rc = OH_NativeWindow_NativeWindowSetScalingModeV2(window, OH_SCALING_MODE_SCALE_TO_WINDOW_V2);
    OH_LOG_Print(LOG_APP, LOG_INFO, kLogDomain, kLogTag, "scaling fit rc=%{public}d", scale_rc);
    int result = 0;
    if (g_vd.width > 0 && g_vd.height > 0) {
        result = create_codec_locked();
    }
    return result;
}

extern "C" int video_decoder_configure(int width, int height, int fps, int is_h265) {
    std::lock_guard<std::mutex> guard(g_vd.lock);
    bool changed = width != g_vd.width || height != g_vd.height ||
                   is_h265 != g_vd.is_h265 || g_vd.codec == nullptr;
    if (width > 0) {
        g_vd.width = width;
    }
    if (height > 0) {
        g_vd.height = height;
    }
    if (fps > 0) {
        g_vd.fps = fps;
    }
    g_vd.is_h265 = is_h265 ? 1 : 0;
    if (!changed) {
        return 0;
    }
    if (g_vd.window == nullptr) {
        return 0;
    }
    return create_codec_locked();
}

extern "C" int video_decoder_submit(const unsigned char *data, int len, int is_h265,
                                    uint64_t presentation_ns) {
    if (data == nullptr || len <= 0) {
        return -1;
    }
    int64_t pts_us = static_cast<int64_t>(presentation_ns / 1000ULL);
    std::lock_guard<std::mutex> guard(g_vd.lock);
    if (g_vd.window == nullptr) {
        return -1;
    }
    if (g_vd.codec == nullptr || g_vd.is_h265 != (is_h265 ? 1 : 0)) {
        g_vd.is_h265 = is_h265 ? 1 : 0;
        if (create_codec_locked() != 0) {
            return -1;
        }
    }
    if (g_vd.paused) {
        return 0;
    }
    if (g_vd.want_idr) {
        if (!is_keyframe(data, len, g_vd.is_h265)) {
            return 0;
        }
        g_vd.want_idr = false;
    }
    if (g_vd.pts_base_us < 0) {
        g_vd.pts_base_us = pts_us;
    }
    int64_t relative = pts_us - g_vd.pts_base_us;
    if (relative < 0) {
        relative = 0;
    }
    if (g_vd.submit_in == 0) {
        OH_LOG_Print(LOG_APP, LOG_INFO, kLogDomain, kLogTag,
                     "vdec first nal len=%{public}d b0=%{public}d b1=%{public}d b4=%{public}d",
                     len, (int) data[0], len > 1 ? (int) data[1] : -1,
                     len > 4 ? (int) data[4] : -1);
    }
    int no2 = nal_off(data, len);
    int hdr2 = (no2 < len) ? data[no2] : 0;
    int nt2 = g_vd.is_h265 ? ((hdr2 >> 1) & 0x3f) : (hdr2 & 0x1f);
    bool cfg = g_vd.is_h265 ? (nt2 == 32 || nt2 == 33 || nt2 == 34) : (nt2 == 7 || nt2 == 8);
    {
        std::lock_guard<std::mutex> qguard(g_vd.qlock);
        PendingNal nal;
        nal.pts = relative;
        nal.cfg = cfg;
        nal.data.assign(data, data + len);
        g_vd.pending.push_back(std::move(nal));
        if (g_vd.pending.size() > 240) {
            g_vd.pending.pop_front();
            g_vd.push_again++;
        }
        g_vd.submit_in++;
        if ((g_vd.submit_in % 30) == 0) {
            OH_LOG_Print(LOG_APP, LOG_INFO, kLogDomain, kLogTag,
                         "vdec in=%{public}lld ok=%{public}lld again=%{public}lld err=%{public}lld out=%{public}lld q=%{public}d",
                         (long long) g_vd.submit_in, (long long) g_vd.push_ok,
                         (long long) g_vd.push_again, (long long) g_vd.push_err,
                         (long long) g_vd.decoded_frames, (int) g_vd.pending.size());
        }
        pump_input_locked();
    }
    return 0;
}

extern "C" void video_decoder_flush(void) {
    std::lock_guard<std::mutex> guard(g_vd.lock);
    /* Do NOT call OH_VideoDecoder_Flush: in asynchronous mode the codec does not
     * re-deliver input buffers afterwards, so every cached slot would be lost and
     * the picture freezes for good. Dropping the queued NALs is enough. */
    {
        std::lock_guard<std::mutex> qguard(g_vd.qlock);
        g_vd.pending.clear();
    }
    g_vd.want_idr = true;
    g_vd.pts_base_us = -1;
}

extern "C" void video_decoder_pause(void) {
    std::lock_guard<std::mutex> guard(g_vd.lock);
    std::lock_guard<std::mutex> qguard(g_vd.qlock);
    g_vd.paused = true;
}

extern "C" void video_decoder_resume(void) {
    std::lock_guard<std::mutex> guard(g_vd.lock);
    std::lock_guard<std::mutex> qguard(g_vd.qlock);
    g_vd.paused = false;
    g_vd.want_idr = true;
    pump_input_locked();
}

extern "C" void video_decoder_destroy(void) {
    std::lock_guard<std::mutex> guard(g_vd.lock);
    destroy_codec_locked();
    if (g_vd.window != nullptr && g_vd.window_owned) {
        OH_NativeWindow_DestroyNativeWindow(g_vd.window);
    }
    g_vd.window = nullptr;
    g_vd.window_owned = false;
    g_vd.width = g_vd.height = 0;
    g_vd.is_h265 = 0;
    g_vd.fps = 60;
    g_vd.decoded_frames = 0;
    g_vd.push_ok = g_vd.push_again = g_vd.push_err = g_vd.submit_in = 0;
}

extern "C" void video_decoder_get_stats(int *decoded, int *width, int *height, int *codec) {
    std::lock_guard<std::mutex> guard(g_vd.lock);
    if (decoded != nullptr) *decoded = static_cast<int>(g_vd.decoded_frames);
    uint64_t picture = g_vd.picture_size.load(std::memory_order_relaxed);
    if (width != nullptr) *width = (int) (picture >> 32);
    if (height != nullptr) *height = (int) (picture & 0xffffffffu);
    if (codec != nullptr) *codec = g_vd.codec == nullptr ? 0 : (g_vd.is_h265 ? 2 : 1);
}
