#include <jni.h>
#include <dlfcn.h>
#include <pthread.h>
#include <multimedia/image/image_pixel_map.h>
#include "pixel_convert.h"

extern "C" JNIEXPORT jboolean JNICALL Java_com_miaoweiwei_flowcast_TvPixels_convert(
    JNIEnv *env, jclass cls, jobject direct, jbyteArray copy, jintArray target,
    jint width, jint height, jint stride, jint rows, jint out_width, jint out_height) {
    (void)cls;
    if (!target || (!direct && !copy)) return JNI_FALSE;
    jint count = env->GetArrayLength(target);
    jlong size = direct ? env->GetDirectBufferCapacity(direct) : env->GetArrayLength(copy);
    void *source = direct ? env->GetDirectBufferAddress(direct) :
        (void *)env->GetByteArrayElements(copy, NULL);
    if (!source) return JNI_FALSE;
    jint *pixels = env->GetIntArrayElements(target, NULL);
    int ok = convert_pixels((const uint8_t *)source, size, (uint32_t *)pixels, count, width, height, stride, rows, out_width, out_height);
    if (pixels) env->ReleaseIntArrayElements(target, pixels, ok ? 0 : JNI_ABORT);
    if (!direct) env->ReleaseByteArrayElements(copy, (jbyte *)source, JNI_ABORT);
    return ok ? JNI_TRUE : JNI_FALSE;
}

// The public PixelMap NDK is optional on older FA firmware. Resolve it on the
// first direct-write attempt so the original array converter can always load.
static pthread_once_t pixelmap_once = PTHREAD_ONCE_INIT;
static decltype(&GetImageInfo) image_info;
static decltype(&AccessPixels) access_pixels;
static decltype(&UnAccessPixels) unaccess_pixels;

static void load_pixelmap_api() {
    void *library = dlopen("libimage_pixelmap.z.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) return;
    image_info = reinterpret_cast<decltype(image_info)>(dlsym(library, "GetImageInfo"));
    access_pixels = reinterpret_cast<decltype(access_pixels)>(dlsym(library, "AccessPixels"));
    unaccess_pixels = reinterpret_cast<decltype(unaccess_pixels)>(dlsym(library, "UnAccessPixels"));
    if (!image_info || !access_pixels || !unaccess_pixels) {
        image_info = nullptr;
        access_pixels = nullptr;
        unaccess_pixels = nullptr;
        dlclose(library);
    }
}

// Access the newly allocated image only before publishing it to AGP. Once the
// compositor has seen a PixelMap its pixels are never modified.
extern "C" JNIEXPORT jboolean JNICALL Java_com_miaoweiwei_flowcast_TvPixels_convertMap(
    JNIEnv *env, jclass, jobject direct, jobject map,
    jint width, jint height, jint stride, jint rows, jint out_width, jint out_height) {
    const uint8_t *source = (const uint8_t *)env->GetDirectBufferAddress(direct);
    jlong size = env->GetDirectBufferCapacity(direct);
    pthread_once(&pixelmap_once, load_pixelmap_api);
    OhosPixelMapInfo info{};
    if (!image_info || !source || !map || image_info(env, map, info) != OHOS_IMAGE_RESULT_SUCCESS ||
        info.pixelFormat != OHOS_PIXEL_MAP_FORMAT_RGBA_8888 || (int)info.width != out_width ||
        (int)info.height != out_height || info.rowSize % 4 != 0) return JNI_FALSE;
    uint64_t count = (uint64_t)(info.rowSize / 4) * info.height;
    if (count > INT32_MAX) return JNI_FALSE;
    void *dest = nullptr;
    if (access_pixels(env, map, &dest) != OHOS_IMAGE_RESULT_SUCCESS) return JNI_FALSE;
    int ok = convert_pixels_to(source, size, (uint32_t *)dest, (int)count, width, height, stride,
                               rows, out_width, out_height, (int)(info.rowSize / 4), 1);
    return unaccess_pixels(env, map) == OHOS_IMAGE_RESULT_SUCCESS && ok ? JNI_TRUE : JNI_FALSE;
}
