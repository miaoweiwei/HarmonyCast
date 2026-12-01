#include <cassert>
#include <cstdio>
#include <unistd.h>
#include "../entry/src/main/cpp/video_decoder.cpp"

// The SDK may drain outstanding callbacks before returning from Stop/Destroy.
// Exercise the production receiver with real SDK declarations and synchronous
// codec callbacks, including an input slot delivered by Start itself.
struct OH_AVBuffer {
    uint8_t bytes[16]{};
    OH_AVCodecBufferAttr attr{};
};
struct OH_AVCodec {
    uint32_t generation;
    OH_AVCodecCallback callbacks{};
    void *user = nullptr;
    OH_AVBuffer input{};
};
struct OH_AVFormat { int32_t width, height; };

static OH_AVCodec *active;
static uint32_t created, destroyed, released_windows, rendered;
static std::vector<uint8_t> submitted;

extern "C" {
const char *OH_MD_KEY_WIDTH = "width";
const char *OH_MD_KEY_HEIGHT = "height";
const char *OH_MD_KEY_VIDEO_PIC_WIDTH = "picture_width";
const char *OH_MD_KEY_VIDEO_PIC_HEIGHT = "picture_height";
const char *OH_MD_KEY_VIDEO_CROP_LEFT = "crop_left";
const char *OH_MD_KEY_VIDEO_CROP_RIGHT = "crop_right";
const char *OH_MD_KEY_VIDEO_CROP_TOP = "crop_top";
const char *OH_MD_KEY_VIDEO_CROP_BOTTOM = "crop_bottom";
const char *OH_MD_KEY_PIXEL_FORMAT = "pixel_format";
const char *OH_MD_KEY_FRAME_RATE = "frame_rate";
const char *OH_MD_KEY_VIDEO_ENABLE_LOW_LATENCY = "low_latency";
int OH_LOG_Print(LogType, LogLevel, unsigned int, const char *, const char *, ...) { return 0; }

OH_AVCodec *OH_VideoDecoder_CreateByMime(const char *) {
    assert(!active);
    return active = new OH_AVCodec{++created};
}
OH_AVErrCode OH_VideoDecoder_RegisterCallback(OH_AVCodec *codec, OH_AVCodecCallback callback, void *user) {
    codec->callbacks = callback;
    codec->user = user;
    return AV_ERR_OK;
}
OH_AVFormat *OH_AVFormat_CreateVideoFormat(const char *, int32_t width, int32_t height) {
    return new OH_AVFormat{width, height};
}
void OH_AVFormat_Destroy(OH_AVFormat *format) { delete format; }
bool OH_AVFormat_SetIntValue(OH_AVFormat *, const char *, int32_t) { return true; }
bool OH_AVFormat_GetIntValue(OH_AVFormat *format, const char *key, int32_t *value) {
    if (key == OH_MD_KEY_VIDEO_PIC_WIDTH) *value = format->width;
    else if (key == OH_MD_KEY_VIDEO_PIC_HEIGHT) *value = format->height;
    else return false;
    return true;
}
OH_AVErrCode OH_VideoDecoder_Configure(OH_AVCodec *, OH_AVFormat *) { return AV_ERR_OK; }
OH_AVErrCode OH_VideoDecoder_Prepare(OH_AVCodec *) { return AV_ERR_OK; }
OH_AVErrCode OH_VideoDecoder_SetSurface(OH_AVCodec *, OHNativeWindow *) { return AV_ERR_OK; }
int32_t OH_NativeWindow_CreateNativeWindowFromSurfaceId(uint64_t surface, OHNativeWindow **out) {
    *out = reinterpret_cast<OHNativeWindow *>(new uint64_t{surface});
    return 0;
}
int32_t OH_NativeWindow_NativeWindowSetScalingModeV2(OHNativeWindow *, OHScalingModeV2) { return 0; }
void OH_NativeWindow_DestroyNativeWindow(OHNativeWindow *window) {
    delete reinterpret_cast<uint64_t *>(window);
    ++released_windows;
}
OH_AVErrCode OH_VideoDecoder_Start(OH_AVCodec *codec) {
    codec->callbacks.onNeedInputBuffer(codec, codec->generation, &codec->input, codec->user);
    return AV_ERR_OK;
}
OH_AVErrCode OH_VideoDecoder_Stop(OH_AVCodec *codec) {
    codec->callbacks.onNewOutputBuffer(codec, 17, &codec->input, codec->user);
    codec->callbacks.onNeedInputBuffer(codec, codec->generation, &codec->input, codec->user);
    return AV_ERR_OK;
}
OH_AVErrCode OH_VideoDecoder_Destroy(OH_AVCodec *codec) {
    codec->callbacks.onNewOutputBuffer(codec, 18, &codec->input, codec->user);
    ++destroyed;
    active = nullptr;
    delete codec;
    return AV_ERR_OK;
}
uint8_t *OH_AVBuffer_GetAddr(OH_AVBuffer *buffer) { return buffer->bytes; }
int32_t OH_AVBuffer_GetCapacity(OH_AVBuffer *buffer) { return sizeof(buffer->bytes); }
OH_AVErrCode OH_AVBuffer_SetBufferAttr(OH_AVBuffer *buffer, const OH_AVCodecBufferAttr *attr) {
    buffer->attr = *attr;
    return AV_ERR_OK;
}
OH_AVErrCode OH_VideoDecoder_PushInputBuffer(OH_AVCodec *codec, uint32_t index) {
    assert(codec == active && index == codec->generation && codec->input.attr.size == 2);
    submitted.push_back(codec->input.bytes[1]);
    return AV_ERR_OK;
}
OH_AVErrCode OH_VideoDecoder_RenderOutputBuffer(OH_AVCodec *, uint32_t) {
    ++rendered;
    return AV_ERR_OK;
}
OH_AVErrCode OH_VideoDecoder_FreeOutputBuffer(OH_AVCodec *, uint32_t) { return AV_ERR_OK; }
}

static void submit(uint8_t marker) {
    const uint8_t idr[] = {0x65, marker};
    assert(video_decoder_submit(idr, sizeof(idr), 0, 100000) == 0);
}
static void check_stats(int frames, int width, int height) {
    int count = -1, w = -1, h = -1;
    video_decoder_get_stats(&count, &w, &h, nullptr);
    assert(count == frames && w == width && h == height);
}
int main() {
    alarm(5); // Fail the regression if an SDK callback waits on the teardown thread.
    assert(video_decoder_attach_surface_id(1) == 0 && created == 0);
    assert(video_decoder_configure(1920, 1080, 60, 0) == 0 && created == 1);
    OH_AVFormat picture{1920, 1080};
    active->callbacks.onStreamChanged(active, &picture, active->user);
    submit(1); // consumed by the input slot delivered during Start
    submit(2); // still queued when the app goes to background
    active->callbacks.onNewOutputBuffer(active, 2, &active->input, active->user);
    check_stats(1, 1920, 1080);
    assert(submitted == std::vector<uint8_t>{1});
    video_decoder_destroy();
    check_stats(0, 0, 0);
    assert(destroyed == 1 && released_windows == 1 && rendered == 1);
    assert(submitted == std::vector<uint8_t>{1});

    assert(video_decoder_attach_surface_id(2) == 0 && created == 1);
    assert(video_decoder_configure(1280, 720, 30, 0) == 0 && created == 2);
    check_stats(0, 0, 0);
    submit(3);
    assert((submitted == std::vector<uint8_t>{1, 3}));
    video_decoder_destroy();
    video_decoder_destroy();
    assert(destroyed == 2 && released_windows == 2);
    alarm(0);
    puts("PASS video teardown: synchronous callback drain, surface release, fresh input queue and clean rebind");
}
