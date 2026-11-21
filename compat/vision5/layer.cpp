#include <dlfcn.h>
#include <native_layer_jni.h>
#include <pthread.h>
#include "layer_frame.h"

namespace {
pthread_once_t once = PTHREAD_ONCE_INIT;
decltype(&GetNativeLayer) get_layer = nullptr;
decltype(&NativeLayerHandle) handle = nullptr;

// These are the RGBA8888 and RGBX8888 buffer patterns used by the Vision
// native layer. Check the actual locked buffer before writing four-byte pixels.
constexpr int RGBA8888 = 1;
constexpr int RGBX8888 = 2;

void load_api() {
    void *lib = dlopen("libzgraphic.z.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return;
    get_layer = reinterpret_cast<decltype(get_layer)>(dlsym(lib, "GetNativeLayer"));
    handle = reinterpret_cast<decltype(handle)>(dlsym(lib, "NativeLayerHandle"));
    if (!get_layer || !handle) {
        get_layer = nullptr;
        handle = nullptr;
        dlclose(lib);
    }
}
}

extern "C" JNIEXPORT jlong JNICALL Java_com_miaoweiwei_flowcast_TvVideoLayer_open(
    JNIEnv *env, jclass, jobject surface) {
    pthread_once(&once, load_api);
    if (!get_layer || !surface) return 0;
    NativeLayer *layer = get_layer(env, surface);
    if (!layer) return 0;
    handle(layer, ACQUIRE_REF);
    int format = handle(layer, GET_FORMAT);
    if (format != RGBA8888 && format != RGBX8888 && handle(layer, SET_FORMAT, RGBA8888) != 0) {
        handle(layer, RELEASE_REF);
        return 0;
    }
    return reinterpret_cast<jlong>(layer);
}

extern "C" JNIEXPORT void JNICALL Java_com_miaoweiwei_flowcast_TvVideoLayer_retain(
    JNIEnv *, jclass, jlong pointer) {
    handle(reinterpret_cast<NativeLayer *>(pointer), ACQUIRE_REF);
}

extern "C" JNIEXPORT void JNICALL Java_com_miaoweiwei_flowcast_TvVideoLayer_release(
    JNIEnv *, jclass, jlong pointer) {
    handle(reinterpret_cast<NativeLayer *>(pointer), RELEASE_REF);
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_miaoweiwei_flowcast_TvVideoLayer_post(
    JNIEnv *env, jclass, jlong pointer, jobject nv12, jint w, jint h, jint stride, jint rows, jboolean fill) {
    auto *layer = reinterpret_cast<NativeLayer *>(pointer);
    const uint8_t *source = static_cast<const uint8_t *>(env->GetDirectBufferAddress(nv12));
    jlong length = env->GetDirectBufferCapacity(nv12);
    if (!layer || !source || length <= 0) return JNI_FALSE;
    NativeLayerBuffer buffer{};
    HArea *entire = nullptr;
    if (handle(layer, LOCK_LAYER, &buffer, entire) != 0) return JNI_FALSE;
    bool valid = (buffer.buffer_pattern == RGBA8888 || buffer.buffer_pattern == RGBX8888) &&
        draw_layer_frame(source, length, w, h, stride, rows, static_cast<uint32_t *>(buffer.buffer_bits),
                         buffer.buffer_width, buffer.buffer_height, buffer.buffer_steps, fill);
    int result = handle(layer, DRAW_LAYER);
    return valid && result == 0 ? JNI_TRUE : JNI_FALSE;
}
