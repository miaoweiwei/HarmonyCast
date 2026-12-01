// Exercise the phone N-API bridge on Node with substitutes for the receiver
// transport, native decoder and device logging.
#include <thread>
#include "../entry/src/main/cpp/media_snapshot.h"
#define napi_module_register ignore_phone_module
#include "../entry/src/main/cpp/napi_glue.cpp"
#undef napi_module_register

extern "C" void ignore_phone_module(napi_module *) {}
extern "C" int OH_LOG_Print(LogType, LogLevel, unsigned, const char *, const char *, ...) { return 0; }
extern "C" int video_decoder_configure(int, int, int, int) { return 0; }

static uint64_t last_surface = 0;
static bool sender_connected = false;
extern "C" void cast_stop() { sender_connected = false; }
extern "C" int cast_stop_if_idle() { return !sender_connected; }
extern "C" void video_decoder_destroy() {
    // A running transport may still hand a video frame to the decoder.
    if (sender_connected) std::abort();
    last_surface = 0;
}

static napi_value connect_sender(napi_env, napi_callback_info) {
    sender_connected = true;
    return nullptr;
}

extern "C" int video_decoder_attach_surface_id(uint64_t surface) {
    last_surface = surface;
    return surface == 13 ? -1 : 0;
}

static napi_value surface_id(napi_env env, napi_callback_info) {
    napi_value out;
    napi_create_string_utf8(env, std::to_string(last_surface).c_str(), NAPI_AUTO_LENGTH, &out);
    return out;
}

static napi_value post_logs(napi_env env, napi_callback_info) {
    std::thread([] {
        std::string message(1024, 'x');
        for (int i = 0; i < 1024; ++i) cast_notify_log(2, message.c_str());
    }).join();
    return nullptr;
}

static napi_value post_info(napi_env env, napi_callback_info) {
    std::thread([] {
        cast_video_info_t info = {1, 1920, 1080, 8, 4, 1280, 720};
        cast_notify_video_info(&info);
        cast_notify_conn_count(1);
    }).join();
    return nullptr;
}

static napi_value seed_media(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value param;
    bool video = false;
    napi_get_cb_info(env, info, &argc, &param, nullptr, nullptr);
    napi_get_value_bool(env, param, &video);
    if (video) {
        media_play_video("http://127.0.0.1/movie.mp4", 0.25);
    } else {
        const uint8_t png[] = {
            0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
            0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
            0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde, 0x00, 0x00, 0x00,
            0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xd0, 0xa8, 0xf8, 0x0f,
            0x00, 0x02, 0x6b, 0x01, 0xa0, 0x6b, 0x09, 0xc8, 0x6d, 0x00, 0x00, 0x00,
            0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
        };
        media_set_photo(media_image(png, sizeof(png)));
    }
    return nullptr;
}

static napi_value observed_position(napi_env env, napi_callback_info) {
    napi_value value;
    napi_create_double(env, media_playback().position, &value);
    return value;
}

extern "C" NAPI_MODULE_EXPORT napi_value napi_register_module_v1(napi_env env, napi_value exports) {
    napi_property_descriptor methods[] = {
        {"connectSender", nullptr, connect_sender, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stop", nullptr, n_stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stopIfIdle", nullptr, n_stop_if_idle, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSurface", nullptr, n_set_surface, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"surfaceId", nullptr, surface_id, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setCallbacks", nullptr, n_set_callbacks, nullptr, nullptr, nullptr, napi_default, nullptr},
        { "getMediaSnapshot", nullptr, n_get_media, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "reportMediaVideo", nullptr, n_report_media_video, nullptr, nullptr, nullptr, napi_default, nullptr },
        { "finishMediaVideo", nullptr, n_finish_media_video, nullptr, nullptr, nullptr, napi_default, nullptr },
        {"seedMedia", nullptr, seed_media, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"observedPosition", nullptr, observed_position, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"postLogs", nullptr, post_logs, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"postInfo", nullptr, post_info, nullptr, nullptr, nullptr, napi_default, nullptr}
    };
    napi_define_properties(env, exports, sizeof(methods) / sizeof(methods[0]), methods);
    return exports;
}
