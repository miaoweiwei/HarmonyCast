// Exercise the phone N-API bridge on Node with substitutes for the receiver
// transport, native decoder and device logging.
#include <thread>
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

extern "C" NAPI_MODULE_EXPORT napi_value napi_register_module_v1(napi_env env, napi_value exports) {
    napi_property_descriptor methods[] = {
        {"connectSender", nullptr, connect_sender, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stop", nullptr, n_stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stopIfIdle", nullptr, n_stop_if_idle, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSurface", nullptr, n_set_surface, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"surfaceId", nullptr, surface_id, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setCallbacks", nullptr, n_set_callbacks, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"postLogs", nullptr, post_logs, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"postInfo", nullptr, post_info, nullptr, nullptr, nullptr, napi_default, nullptr}
    };
    napi_define_properties(env, exports, sizeof(methods) / sizeof(methods[0]), methods);
    return exports;
}
