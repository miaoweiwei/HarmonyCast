/*
 * napi_glue.cpp - the ArkTS <-> UxPlay boundary.
 *
 * Exposes the module "libentry.so" exports to ArkTS:
 *   start(config)                   -> number (0 ok, negative = cast_start error)
 *   stop()                          -> void
 *   isRunning()                     -> boolean
 *   getStats()                      -> { connections, videoFrames, audioFrames, width, height, codec }
 *   getServiceName()                -> string
 *   getHttpPort()                   -> number
 *   setSurface(windowId)            -> boolean  (attach the XComponent surface)
 *   setCallbacks({ onVideoInfo, onAudioFormat, onAudioFrame,
 *                  onConnCount, onClient, onMirrorRunning, onLog })
 *
 * Video frames: one Annex-B NAL unit per call. They are handed to video_decoder.cpp
 * (OH_VideoDecoder + OHNativeWindow), never to JS, so no frame data crosses the
 * JS bridge. Audio frames also stay in the native renderer. The small control
 * and diagnostic events use a thread-safe function to reach ArkTS.
 *
 * GPLv3: derived from UxPlay (https://github.com/FDH2/UxPlay).
 */

#include <atomic>
#include <charconv>
#include <cmath>
#include <dlfcn.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <ace/xcomponent/native_interface_xcomponent.h>
#include <napi/native_api.h>
#include <multimedia/player_framework/native_avcapability.h>
#include <hilog/log.h>
#include <js_native_api.h>

extern "C" {
#include "cast_bridge.h"
#include "audio_renderer.h"
#include "cast_server.h"
}

#include "display_profile.h"
#include "media_snapshot.h"
#include "video_decoder.h"
#include "airplay_events.h"

#define GLUE_LOG_TAG "HarmonyCast"
#define GLUE_LOG_DOMAIN 0x0001
#define LOGI(...) OH_LOG_Print(LOG_APP, LOG_INFO, GLUE_LOG_DOMAIN, GLUE_LOG_TAG, __VA_ARGS__)
#define LOGE(...) OH_LOG_Print(LOG_APP, LOG_ERROR, GLUE_LOG_DOMAIN, GLUE_LOG_TAG, __VA_ARGS__)

/* ------------------------------------------------------- thread hopping */

/* raop calls us on its own threads. ArkTS values may only be touched on the JS
 * thread, so every event is marshalled with napi_call_threadsafe_function. */

/* Each registration owns its receiver, handler snapshot and event queue. */
enum EventKind {
    EV_VIDEO_INFO = 0,
    EV_AUDIO_FORMAT,
    EV_AUDIO_FRAME,
    EV_CONN_COUNT,
    EV_CLIENT,
    EV_MIRROR_RUNNING,
    EV_LOG,
    EV_COUNT
};

static const char *const handler_names[EV_COUNT] = {
    "onVideoInfo", "onAudioFormat", "onAudioFrame", "onConnCount", "onClient", "onMirrorRunning", "onLog"
};

struct CallbackSet {
    napi_threadsafe_function queue = nullptr;
    napi_ref receiver = nullptr;
    napi_ref handlers[EV_COUNT] = {};
};

static std::mutex callback_lock;
static CallbackSet *current_callbacks = nullptr;

/* Payload posted to the JS thread. Video frames do NOT use this path - they go
 * straight to video_decoder.cpp - so no NAL data is copied here. */
struct EventPayload {
    int kind = 0;
    int i0 = 0;
    int i1 = 0;
    int i2 = 0;
    int i3 = 0;
    cast_video_info_t video = {};
    uint64_t u0 = 0;
    std::string s0;
    std::string s1;
    std::string s2;
};

static void finalize_callbacks(napi_env env, void *data, void *) {
    std::unique_ptr<CallbackSet> callbacks(static_cast<CallbackSet *>(data));
    {
        std::lock_guard<std::mutex> guard(callback_lock);
        if (current_callbacks == callbacks.get()) current_callbacks = nullptr;
    }
    if (env) {
        for (napi_ref handler : callbacks->handlers) {
            if (handler) napi_delete_reference(env, handler);
        }
        if (callbacks->receiver) napi_delete_reference(env, callbacks->receiver);
    }
}

/* A closing environment may drain queued items with a null env. N-API owns
 * the TSFN, while each successful post transfers one payload to this call. */
static void event_dispatch(napi_env env, napi_value, void *context, void *data) {
    std::unique_ptr<EventPayload> p(static_cast<EventPayload *>(data));
    if (!env || !p) return;
    auto *callbacks = static_cast<CallbackSet *>(context);
    {
        std::lock_guard<std::mutex> guard(callback_lock);
        if (callbacks != current_callbacks) return;
    }
    napi_handle_scope scope;
    if (napi_open_handle_scope(env, &scope) != napi_ok) return;
    napi_value js_cb, receiver;
    if (napi_get_reference_value(env, callbacks->handlers[p->kind], &js_cb) != napi_ok ||
        napi_get_reference_value(env, callbacks->receiver, &receiver) != napi_ok) {
        napi_close_handle_scope(env, scope);
        return;
    }
    napi_value args[6];
    size_t argc = 0;

    switch (p->kind) {
    case EV_VIDEO_INFO: {
        napi_create_object(env, &args[0]);
        napi_value v;
        napi_get_boolean(env, p->video.is_h265 != 0, &v);
        napi_set_named_property(env, args[0], "isH265", v);
        napi_create_int32(env, p->video.width, &v);
        napi_set_named_property(env, args[0], "width", v);
        napi_create_int32(env, p->video.height, &v);
        napi_set_named_property(env, args[0], "height", v);
        napi_create_int32(env, p->video.width_source, &v);
        napi_set_named_property(env, args[0], "widthSource", v);
        napi_create_int32(env, p->video.height_source, &v);
        napi_set_named_property(env, args[0], "heightSource", v);
        napi_create_int32(env, p->video.x_offset, &v);
        napi_set_named_property(env, args[0], "xOffset", v);
        napi_create_int32(env, p->video.y_offset, &v);
        napi_set_named_property(env, args[0], "yOffset", v);
        argc = 1;
        break;
    }
    case EV_AUDIO_FORMAT: {
        napi_create_object(env, &args[0]);
        napi_value v;
        napi_create_int32(env, p->i0, &v);
        napi_set_named_property(env, args[0], "ct", v);
        napi_create_int32(env, p->i1, &v);
        napi_set_named_property(env, args[0], "samplesPerFrame", v);
        napi_create_int32(env, p->i2, &v);
        napi_set_named_property(env, args[0], "sampleRate", v);
        napi_create_int32(env, p->i3, &v);
        napi_set_named_property(env, args[0], "channels", v);
        argc = 1;
        break;
    }
    case EV_AUDIO_FRAME: {
        /* { data: ArrayBuffer, ct, pts } - copies the packet; audio is small (<= 1 KB) */
        void *buffer = nullptr;
        napi_value ab;
        size_t len = (size_t) p->i1;
        if (napi_create_arraybuffer(env, len, &buffer, &ab) == napi_ok && buffer) {
            memcpy(buffer, p->s0.data(), len);
        }
        napi_create_object(env, &args[0]);
        napi_set_named_property(env, args[0], "data", ab);
        napi_value v;
        napi_create_int32(env, p->i0, &v);
        napi_set_named_property(env, args[0], "ct", v);
        napi_create_double(env, (double) p->u0, &v);
        napi_set_named_property(env, args[0], "pts", v);
        argc = 1;
        break;
    }
    case EV_CONN_COUNT: {
        napi_create_int32(env, p->i0, &args[0]);
        argc = 1;
        break;
    }
    case EV_CLIENT: {
        napi_create_string_utf8(env, p->s0.c_str(), NAPI_AUTO_LENGTH, &args[0]);
        napi_create_string_utf8(env, p->s1.c_str(), NAPI_AUTO_LENGTH, &args[1]);
        napi_create_string_utf8(env, p->s2.c_str(), NAPI_AUTO_LENGTH, &args[2]);
        argc = 3;
        break;
    }
    case EV_MIRROR_RUNNING: {
        napi_get_boolean(env, p->i0 != 0, &args[0]);
        argc = 1;
        break;
    }
    case EV_LOG: {
        napi_create_int32(env, p->i0, &args[0]);
        napi_create_string_utf8(env, p->s0.c_str(), NAPI_AUTO_LENGTH, &args[1]);
        argc = 2;
        break;
    }
    default:
        break;
    }

    if (argc > 0) {
        napi_value result;
        if (napi_call_function(env, receiver, js_cb, argc, args, &result) != napi_ok) {
            LOGE("js callback failed for event %d", p->kind);
        }
    }
    napi_close_handle_scope(env, scope);
}

static void post_event(EventPayload *p) {
    std::lock_guard<std::mutex> guard(callback_lock);
    if (current_callbacks && current_callbacks->handlers[p->kind]) {
        napi_status status = napi_call_threadsafe_function(current_callbacks->queue, p, napi_tsfn_nonblocking);
        if (status == napi_ok) return;
        // N-API forbids further use of a handle after reporting napi_closing.
        if (status == napi_closing) current_callbacks = nullptr;
    }
    delete p;
}
/* ------------------------------------------ hooks called by the C core */

static std::atomic<unsigned> configured_video_fps{60};

extern "C" void cast_notify_video_info(const cast_video_info_t *info) {
    if (!info) {
        return;
    }
    // Update allocation hints before the new stream arrives. Visible output is
    // still measured by the codec, never inferred from this sender declaration.
    const unsigned fps = hc_display_fps(info->width, info->height, configured_video_fps.load());
    if (video_decoder_configure(info->width, info->height, fps, info->is_h265) != 0) {
        LOGE("video allocation hint configure failed");
    }
    EventPayload *p = new EventPayload();
    p->kind = EV_VIDEO_INFO;
    p->video = *info;
    post_event(p);
}

/* Video frames bypass the JS bridge: straight into OH_VideoDecoder. */
extern "C" void cast_notify_video_frame(const unsigned char *data, int len,
                                         int is_h265, uint64_t presentation_ns) {
    video_decoder_submit(data, len, is_h265, presentation_ns);
}

extern "C" void cast_notify_video_flush(void) {
    video_decoder_flush();
}

extern "C" void cast_notify_video_pause(void) {
    video_decoder_pause();
}

extern "C" void cast_notify_video_resume(void) {
    video_decoder_resume();
}

extern "C" void cast_notify_audio_volume(double volume_db) {
    audio_renderer_set_volume_db(volume_db);
}

static int g_audio_rate = 44100;
static int g_audio_channels = 2;

extern "C" void cast_notify_audio_format(const cast_audio_format_t *fmt) {
    if (!fmt) {
        return;
    }
    if (fmt->sample_rate > 0) g_audio_rate = fmt->sample_rate;
    if (fmt->channels > 0) g_audio_channels = fmt->channels;
    EventPayload *p = new EventPayload();
    p->kind = EV_AUDIO_FORMAT;
    p->i0 = fmt->ct;
    p->i1 = fmt->spf;
    p->i2 = fmt->sample_rate;
    p->i3 = fmt->channels;
    post_event(p);
}

/* Audio frames are decoded natively by audio_renderer.cpp; nothing crosses the JS bridge. */
extern "C" void cast_notify_audio_frame(const unsigned char *data, int len, int ct,
                                         uint64_t presentation_ns) {
    (void) presentation_ns;
    if (!data || len <= 0) {
        return;
    }
    audio_renderer_push_compressed(data, (size_t) len, ct, g_audio_rate, g_audio_channels);
}

extern "C" void cast_notify_audio_flush(void) {
    audio_renderer_flush();
}

extern "C" void cast_notify_conn_count(int count) {
    EventPayload *p = new EventPayload();
    p->kind = EV_CONN_COUNT;
    p->i0 = count;
    post_event(p);
}

extern "C" void cast_notify_client(const char *name, const char *model, const char *device_id) {
    EventPayload *p = new EventPayload();
    p->kind = EV_CLIENT;
    p->s0 = name ? name : "";
    p->s1 = model ? model : "";
    p->s2 = device_id ? device_id : "";
    post_event(p);
}

extern "C" void cast_notify_pin(const char *) {
    // ArkUI reads the current challenge on its UI timer, including expiry.
}

extern "C" void cast_notify_mirror_running(int running) {
    EventPayload *p = new EventPayload();
    p->kind = EV_MIRROR_RUNNING;
    p->i0 = running ? 1 : 0;
    post_event(p);
}

extern "C" void cast_notify_log(int level, const char *msg) {
    if (!msg) {
        return;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, GLUE_LOG_DOMAIN, GLUE_LOG_TAG, "[core] %{public}s", msg);
    EventPayload *p = new EventPayload();
    p->kind = EV_LOG;
    p->i0 = level;
    p->s0 = msg;
    post_event(p);
}
/* ------------------------------------------------------------ JS bindings */

static bool js_get_utf8(napi_env env, napi_value obj, const char *key, char *dst, size_t cap) {
    napi_value v;
    napi_valuetype type;
    if (!dst || cap == 0) {
        return false;
    }
    dst[0] = 0;
    if (napi_get_named_property(env, obj, key, &v) != napi_ok) {
        return false;
    }
    if (napi_typeof(env, v, &type) != napi_ok || type != napi_string) {
        return false;
    }
    size_t written = 0;
    if (napi_get_value_string_utf8(env, v, dst, cap, &written) != napi_ok) {
        return false;
    }
    return written > 0;
}

static int js_get_int(napi_env env, napi_value obj, const char *key, int fallback) {
    napi_value v;
    napi_valuetype type;
    if (napi_get_named_property(env, obj, key, &v) != napi_ok) {
        return fallback;
    }
    if (napi_typeof(env, v, &type) != napi_ok || type != napi_number) {
        return fallback;
    }
    int32_t out = fallback;
    napi_get_value_int32(env, v, &out);
    return out;
}

/* --------------------------------------------------------------- exports */

static napi_value n_start(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    napi_value this_arg;
    void *data = nullptr;
    napi_get_cb_info(env, info, &argc, argv, &this_arg, &data);

    cast_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    char name[128];
    char mac[64];
    char keyfile[512];
    name[0] = 0;
    mac[0] = 0;
    keyfile[0] = 0;
    napi_valuetype type = napi_undefined;
    if (argc >= 1) {
        napi_typeof(env, argv[0], &type);
    }
    if (type == napi_object) {
        js_get_utf8(env, argv[0], "name", name, sizeof(name));
        js_get_utf8(env, argv[0], "mac", mac, sizeof(mac));
        js_get_utf8(env, argv[0], "keyfile", keyfile, sizeof(keyfile));
        cfg.width = js_get_int(env, argv[0], "width", 1920);
        cfg.height = js_get_int(env, argv[0], "height", 1080);
        cfg.refresh_rate = js_get_int(env, argv[0], "refreshRate", 60);
        cfg.max_fps = js_get_int(env, argv[0], "maxFps", 60);
        cfg.overscanned = js_get_int(env, argv[0], "overscanned", 0);
        cfg.audio_enabled = js_get_int(env, argv[0], "audioEnabled", 1);
        cfg.pin = js_get_int(env, argv[0], "pin", 0);
        cfg.h265 = js_get_int(env, argv[0], "h265", 0);
        cfg.log_level = js_get_int(env, argv[0], "logLevel", 2);
    } else {
        cfg.width = 1920;
        cfg.height = 1080;
        cfg.refresh_rate = 60;
        cfg.max_fps = 60;
        cfg.audio_enabled = 1;
        cfg.log_level = 2;
    }
    cfg.name = name[0] ? name : "HarmonyCast";
    cfg.mac = mac[0] ? mac : nullptr;   /* nullptr = host_ohos default device id */
    cfg.keyfile = keyfile[0] ? keyfile : nullptr;

    configured_video_fps.store(cfg.max_fps > 0 ? cfg.max_fps : 60);
    int rc = cast_start(&cfg);
    napi_value out;
    napi_create_int32(env, rc, &out);
    return out;
}

static napi_value n_stop(napi_env env, napi_callback_info info) {
    (void) info;
    cast_stop();
    video_decoder_destroy();
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value n_stop_if_idle(napi_env env, napi_callback_info) {
    const bool stopped = cast_stop_if_idle() != 0;
    if (stopped) video_decoder_destroy();
    napi_value out;
    napi_get_boolean(env, stopped, &out);
    return out;
}

static napi_value n_set_audio_enabled(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    bool enabled = false;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    bool valid = argc == 1 && napi_get_value_bool(env, argv[0], &enabled) == napi_ok;
    if (valid) audio_renderer_set_enabled(enabled ? 1 : 0);
    napi_value out;
    napi_get_boolean(env, valid, &out);
    return out;
}

static napi_value n_supports_video_mode(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    int32_t width, height, fps;
    bool hevc;
    bool supported = false;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) == napi_ok && argc == 4 &&
        napi_get_value_int32(env, argv[0], &width) == napi_ok && width > 0 && width <= 65535 &&
        napi_get_value_int32(env, argv[1], &height) == napi_ok && height > 0 && height <= 65535 &&
        napi_get_value_int32(env, argv[2], &fps) == napi_ok && fps > 0 &&
        napi_get_value_bool(env, argv[3], &hevc) == napi_ok) {
        // Probe the system-recommended decoder selected by CreateByMime for playback.
        OH_AVCapability *cap = OH_AVCodec_GetCapability(hevc ? "video/hevc" : "video/avc", false);
        supported = cap && OH_AVCapability_IsHardware(cap) &&
            OH_AVCapability_AreVideoSizeAndFrameRateSupported(cap, width, height, fps);
    }
    napi_value out;
    napi_get_boolean(env, supported, &out);
    return out;
}

static napi_value n_set_display_size(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    double width = 0, height = 0;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    bool valid = argc == 2 &&
        napi_get_value_double(env, argv[0], &width) == napi_ok &&
        napi_get_value_double(env, argv[1], &height) == napi_ok &&
        width >= 1 && width <= 65535 && height >= 1 && height <= 65535 &&
        width == (int) width && height == (int) height;
    if (valid) valid = cast_set_display_size((int) width, (int) height) == 0;
    napi_value out;
    napi_get_boolean(env, valid, &out);
    return out;
}

static napi_value n_request_display_update(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    double width = 0, height = 0;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    bool valid = argc == 2 &&
        napi_get_value_double(env, argv[0], &width) == napi_ok &&
        napi_get_value_double(env, argv[1], &height) == napi_ok &&
        width >= 1 && width <= 65535 && height >= 1 && height <= 65535 &&
        width == (int) width && height == (int) height;
    int result = valid ? airplay_events_request((int) width, (int) height) : -1;
    LOGI("native display request %{public}dx%{public}d queued result=%{public}d", valid ? (int) width : 0, valid ? (int) height : 0, result);
    napi_value out;
    napi_create_int32(env, result, &out);
    return out;
}

static napi_value n_is_running(napi_env env, napi_callback_info info) {
    (void) info;
    napi_value out;
    napi_get_boolean(env, cast_is_running() != 0, &out);
    return out;
}

static napi_value n_get_service_name(napi_env env, napi_callback_info info) {
    (void) info;
    char name[CAST_SERVICE_NAME_CAPACITY];
    cast_copy_service_name(name);
    napi_value out;
    napi_create_string_utf8(env, name, NAPI_AUTO_LENGTH, &out);
    return out;
}

static napi_value n_get_pairing_pin(napi_env env, napi_callback_info) {
    char pin[5] = {};
    cast_copy_pairing_pin(pin);
    napi_value out;
    napi_create_string_utf8(env, pin, NAPI_AUTO_LENGTH, &out);
    return out;
}

static napi_value n_clear_paired_devices(napi_env env, napi_callback_info info) {
    size_t argc = 1, length = 0, copied = 0;
    napi_value arg;
    char keyfile[512];
    const bool cleared = napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr) == napi_ok &&
        argc == 1 && napi_get_value_string_utf8(env, arg, nullptr, 0, &length) == napi_ok &&
        length > 0 && length < sizeof(keyfile) &&
        napi_get_value_string_utf8(env, arg, keyfile, sizeof(keyfile), &copied) == napi_ok &&
        copied == length && strlen(keyfile) == length && cast_clear_paired_devices(keyfile);
    napi_value out;
    napi_get_boolean(env, cleared, &out);
    return out;
}

static napi_value n_get_http_port(napi_env env, napi_callback_info info) {
    (void) info;
    napi_value out;
    napi_create_int32(env, cast_get_http_port(), &out);
    return out;
}

static napi_value n_get_discovery(napi_env env, napi_callback_info info) {
    (void) info;
    char advertised_name[CAST_SERVICE_NAME_CAPACITY];
    int state = cast_get_discovery(advertised_name);
    napi_value out, value;
    napi_create_object(env, &out);
    napi_create_int32(env, state, &value);
    napi_set_named_property(env, out, "state", value);
    napi_create_string_utf8(env, advertised_name, NAPI_AUTO_LENGTH, &value);
    napi_set_named_property(env, out, "advertisedName", value);
    return out;
}

static napi_value n_get_stats(napi_env env, napi_callback_info info) {
    (void) info;
    int connections = 0;
    int video_frames = 0;
    int audio_frames = 0;
    int width = 0;
    int height = 0;
    int codec = 0;
    cast_get_stats(&connections, &video_frames, &audio_frames, &width, &height, &codec);
    int decoded = 0;
    int dec_width = 0;
    int dec_height = 0;
    int dec_codec = 0;
    video_decoder_get_stats(&decoded, &dec_width, &dec_height, &dec_codec);

    napi_value obj;
    napi_create_object(env, &obj);
    napi_value v;
    napi_create_int32(env, connections, &v);
    napi_set_named_property(env, obj, "connections", v);
    napi_create_int32(env, video_frames, &v);
    napi_set_named_property(env, obj, "videoFrames", v);
    napi_create_int32(env, audio_frames, &v);
    napi_set_named_property(env, obj, "audioFrames", v);
    napi_create_int32(env, decoded, &v);
    napi_set_named_property(env, obj, "decodedFrames", v);
    napi_create_int32(env, connections > 0 && width > 0 ? dec_width : 0, &v);
    napi_set_named_property(env, obj, "width", v);
    napi_create_int32(env, connections > 0 && height > 0 ? dec_height : 0, &v);
    napi_set_named_property(env, obj, "height", v);
    napi_create_int32(env, dec_codec ? dec_codec : codec, &v);
    napi_set_named_property(env, obj, "codec", v);
    int rw = 0, rh = 0, ow = 0, oh = 0;
    cast_get_display_sizes(&rw, &rh, &ow, &oh);
    airplay_event_status_t native{};
    airplay_events_get_status(&native);
    if (native.session && native.ack_width > 0 && native.ack_height > 0) {
        ow = native.ack_width; oh = native.ack_height;
    }
    napi_get_boolean(env, native.ready != 0, &v);
    napi_set_named_property(env, obj, "nativeReady", v);
    napi_get_boolean(env, native.busy != 0, &v);
    napi_set_named_property(env, obj, "nativeBusy", v);
    const char *names[] = {"nativeStatus", "nativeRequestId", "nativeCompletedId", "nativeSession", "nativeRequestedWidth", "nativeRequestedHeight", "nativeCloseCount", "nativeCloseSession", "nativeCloseReason", "nativeCloseErrno", "nativeCloseBytes", "nativeCloseKind"};
    const int values[] = {native.status, (int) native.request_id, (int) native.completed_id, (int) native.session, native.request_width, native.request_height, (int) native.close_count, (int) native.close_session, native.close_reason, native.close_errno, native.close_bytes, native.close_kind};
    for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        napi_create_int32(env, values[i], &v);
        napi_set_named_property(env, obj, names[i], v);
    }
    napi_create_int32(env, rw, &v);
    napi_set_named_property(env, obj, "requestedWidth", v);
    napi_create_int32(env, rh, &v);
    napi_set_named_property(env, obj, "requestedHeight", v);
    napi_create_int32(env, ow, &v);
    napi_set_named_property(env, obj, "offeredWidth", v);
    napi_create_int32(env, oh, &v);
    napi_set_named_property(env, obj, "offeredHeight", v);
    return obj;
}
/* XComponent supplies decimal uint64 IDs. Older callers can still pass an
 * integral JS number when its full value is exactly representable. */
static bool media_number(napi_env env, napi_value object, const char *key, double number) {
    napi_value value;
    return napi_create_double(env, number, &value) == napi_ok &&
           napi_set_named_property(env, object, key, value) == napi_ok;
}

static bool media_text(napi_env env, napi_value object, const char *key, const std::string &text) {
    napi_value value;
    return napi_create_string_utf8(env, text.data(), text.size(), &value) == napi_ok &&
           napi_set_named_property(env, object, key, value) == napi_ok;
}

static bool read_media_id(napi_env env, napi_value arg, uint64_t &id) {
    double value;
    if (napi_get_value_double(env, arg, &value) != napi_ok || !std::isfinite(value) ||
        value != std::trunc(value) || value < 0 || value > 9007199254740991.0) return false;
    id = static_cast<uint64_t>(value);
    return true;
}

static napi_value n_get_media(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    uint64_t known_revision = 0, known_image = 0;
    if (napi_get_cb_info(env, info, &argc, args, nullptr, nullptr) != napi_ok || argc != 2 ||
        !read_media_id(env, args[0], known_revision) || !read_media_id(env, args[1], known_image)) return nullptr;
    MediaSnapshot item = media_snapshot(known_revision);
    if (item.revision == known_revision) return nullptr;
    const bool music = item.audio_active || item.cover || !item.title.empty() ||
                       !item.album.empty() || !item.artist.empty() || item.duration_ms > 0 || item.position_ms > 0;
    const char *kind = item.video.id ? "video" : item.photo ? "photo" : music ? "music" : "";
    const auto picture = item.video.id ? nullptr : item.photo ? item.photo : item.cover;
    napi_value out;
    if (napi_create_object(env, &out) != napi_ok ||
        !media_number(env, out, "revision", item.revision) || !media_text(env, out, "kind", kind) ||
        !media_number(env, out, "imageId", picture ? picture->id : 0) ||
        !media_text(env, out, "title", item.title) || !media_text(env, out, "artist", item.artist) ||
        !media_text(env, out, "album", item.album) ||
        !media_number(env, out, "positionMs", item.duration_ms > 0 || item.position_ms > 0 ? item.position_ms : -1) ||
        !media_number(env, out, "durationMs", item.duration_ms > 0 ? item.duration_ms : -1)) return nullptr;
    if (picture && picture->id != known_image) {
        napi_value buffer;
        void *bytes;
        if (napi_create_arraybuffer(env, picture->bytes.size(), &bytes, &buffer) != napi_ok) return nullptr;
        std::memcpy(bytes, picture->bytes.data(), picture->bytes.size());
        if (napi_set_named_property(env, out, "imageData", buffer) != napi_ok) return nullptr;
    }
    if (item.video.id) {
        napi_value command;
        const MediaVideo &video = item.video;
        if (napi_create_object(env, &command) != napi_ok ||
            !media_number(env, command, "id", video.id) || !media_text(env, command, "url", video.url) ||
            !media_number(env, command, "startFraction", video.start_fraction) ||
            !media_number(env, command, "seekRevision", video.seek_revision) ||
            !media_number(env, command, "seekSeconds", video.seek_seconds) ||
            !media_number(env, command, "rate", video.rate) ||
            napi_set_named_property(env, out, "video", command) != napi_ok) return nullptr;
    }
    return out;
}

static napi_value n_report_media_video(napi_env env, napi_callback_info info) {
    size_t argc = 5;
    napi_value args[5];
    uint64_t id;
    double position, duration, rate;
    bool ready;
    if (napi_get_cb_info(env, info, &argc, args, nullptr, nullptr) == napi_ok && argc == 5 &&
        read_media_id(env, args[0], id) &&
        napi_get_value_double(env, args[1], &position) == napi_ok &&
        napi_get_value_double(env, args[2], &duration) == napi_ok &&
        napi_get_value_double(env, args[3], &rate) == napi_ok &&
        napi_get_value_bool(env, args[4], &ready) == napi_ok) {
        media_report_video(id, position, duration, rate, ready);
    }
    return nullptr;
}

static napi_value n_finish_media_video(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg;
    uint64_t id;
    if (napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr) == napi_ok && argc == 1 &&
        read_media_id(env, arg, id)) media_finish_video(id);
    return nullptr;
}

static uint64_t read_surface_id(napi_env env, napi_value value) {
    napi_valuetype type;
    if (napi_typeof(env, value, &type) != napi_ok) return 0;
    if (type == napi_number) {
        double id;
        if (napi_get_value_double(env, value, &id) == napi_ok &&
            id >= 1 && id <= 9007199254740991.0 && id == std::trunc(id)) {
            return static_cast<uint64_t>(id);
        }
        return 0;
    }
    if (type != napi_string) return 0;
    char decimal[21]; // 20 digits plus the N-API terminator.
    size_t length, copied;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &length) != napi_ok ||
        length == 0 || length >= sizeof(decimal) ||
        napi_get_value_string_utf8(env, value, decimal, sizeof(decimal), &copied) != napi_ok ||
        copied != length) return 0;
    uint64_t id = 0;
    const auto parsed = std::from_chars(decimal, decimal + length, id);
    return parsed.ec == std::errc{} && parsed.ptr == decimal + length ? id : 0;
}

static napi_value n_set_surface(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg;
    uint64_t id = 0;
    if (napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr) == napi_ok && argc == 1) {
        id = read_surface_id(env, arg);
    }
    napi_value out;
    napi_get_boolean(env, id != 0 && video_decoder_attach_surface_id(id) == 0, &out);
    return out;
}

static napi_status prepare_callbacks(napi_env env, napi_value holder, CallbackSet *callbacks) {
    bool any = false;
    for (int kind = 0; kind < EV_COUNT; ++kind) {
        napi_value fn;
        napi_status status = napi_get_named_property(env, holder, handler_names[kind], &fn);
        if (status != napi_ok) return status;
        napi_valuetype type;
        status = napi_typeof(env, fn, &type);
        if (status != napi_ok) return status;
        if (type != napi_function) continue;
        status = napi_create_reference(env, fn, 1, &callbacks->handlers[kind]);
        if (status != napi_ok) return status;
        any = true;
    }
    if (!any) return napi_ok;
    napi_status status = napi_create_reference(env, holder, 1, &callbacks->receiver);
    if (status != napi_ok) return status;
    napi_value name;
    status = napi_create_string_utf8(env, "HarmonyCast callbacks", NAPI_AUTO_LENGTH, &name);
    if (status != napi_ok) return status;
    return napi_create_threadsafe_function(env, nullptr, nullptr, name, 0, 1,
        callbacks, finalize_callbacks, callbacks, event_dispatch, &callbacks->queue);
}

static napi_value n_set_callbacks(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value holder;
    napi_valuetype type;
    bool ok = napi_get_cb_info(env, info, &argc, &holder, nullptr, nullptr) == napi_ok && argc == 1 &&
        napi_typeof(env, holder, &type) == napi_ok && type == napi_object;
    if (ok) {
        auto *next = new CallbackSet();
        ok = prepare_callbacks(env, holder, next) == napi_ok;
        const bool installed = ok && next->queue;
        if (ok) {
            std::lock_guard<std::mutex> guard(callback_lock);
            CallbackSet *previous = current_callbacks;
            current_callbacks = installed ? next : nullptr;
            if (previous) napi_release_threadsafe_function(previous->queue, napi_tsfn_abort);
        }
        if (!installed) finalize_callbacks(env, next, nullptr);
    }
    napi_value out = nullptr;
    napi_get_boolean(env, ok, &out);
    return out;
}
/* ------------------------------------------------------------ module init */

static napi_value Init(napi_env env, napi_value exports) {
    napi_property_descriptor desc[] = {
        { "start", nullptr, n_start, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "stop", nullptr, n_stop, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "stopIfIdle", nullptr, n_stop_if_idle, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "isRunning", nullptr, n_is_running, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "setAudioEnabled", nullptr, n_set_audio_enabled, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "getMediaSnapshot", nullptr, n_get_media, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "reportMediaVideo", nullptr, n_report_media_video, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "finishMediaVideo", nullptr, n_finish_media_video, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "getStats", nullptr, n_get_stats, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "supportsVideoMode", nullptr, n_supports_video_mode, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "setDisplaySize", nullptr, n_set_display_size, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "requestDisplayUpdate", nullptr, n_request_display_update, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "getServiceName", nullptr, n_get_service_name, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "getDiscovery", nullptr, n_get_discovery, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "getPairingPin", nullptr, n_get_pairing_pin, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "clearPairedDevices", nullptr, n_clear_paired_devices, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "getHttpPort", nullptr, n_get_http_port, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "setSurface", nullptr, n_set_surface, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "setCallbacks", nullptr, n_set_callbacks, nullptr, nullptr, nullptr, napi_default, nullptr },
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
    LOGI("HarmonyCast native module loaded");
    return exports;
}

static napi_module g_module = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_register_func = Init,
    .nm_modname = "harmonycast",   /* must match the shared library name */
    .nm_priv = nullptr,
    .reserved = { nullptr, nullptr, nullptr, nullptr },
};
extern "C" __attribute__((constructor)) void RegisterHarmonyCastModule(void) {
    napi_module_register(&g_module);
}
