#include <cassert>
#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>
#include "../entry/src/main/cpp/video_decoder.cpp"

// The SDK may drain outstanding callbacks before returning from Stop/Destroy.
// Exercise the production receiver with real SDK declarations and synchronous
// codec callbacks, including an input slot delivered by Start itself.
static int32_t input_slot_size = 4096;
struct OH_AVBuffer {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(input_slot_size);
    int32_t capacity = input_slot_size;
    OH_AVCodecBufferAttr attr{};
};
struct OH_AVCodec {
    uint32_t generation;
    const char *mime;
    OH_AVCodecCallback callbacks{};
    void *user = nullptr;
    OH_AVBuffer input{};
    OH_AVBuffer secondInput{};
};
struct OH_AVFormat { int32_t width, height; };

static OH_AVCodec *active;
static uint32_t created, destroyed, released_windows, rendered;
static std::vector<uint8_t> submitted;
static bool reject_next_input;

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

OH_AVCodec *OH_VideoDecoder_CreateByMime(const char *mime) {
    assert(!active);
    return active = new OH_AVCodec{++created, mime};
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
uint8_t *OH_AVBuffer_GetAddr(OH_AVBuffer *buffer) { return buffer->bytes.data(); }
int32_t OH_AVBuffer_GetCapacity(OH_AVBuffer *buffer) { return buffer->capacity; }
OH_AVErrCode OH_AVBuffer_SetBufferAttr(OH_AVBuffer *buffer, const OH_AVCodecBufferAttr *attr) {
    buffer->attr = *attr;
    return AV_ERR_OK;
}
OH_AVErrCode OH_VideoDecoder_PushInputBuffer(OH_AVCodec *codec, uint32_t index) {
    assert(codec == active && (index == codec->generation || index == codec->generation + 1000));
    auto& input = index == codec->generation ? codec->input : codec->secondInput;
    assert(input.attr.size > 0 && input.attr.size <= input.capacity);
    if (reject_next_input) {
        reject_next_input = false;
        return AV_ERR_OPERATE_NOT_PERMIT;
    }
    submitted.push_back(input.bytes[input.attr.size - 1]);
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

static void check_input_slot_capacity() {
    std::vector<uint8_t> large(4097, 0x65);
    const size_t before = submitted.size();
    assert(video_decoder_submit(large.data(), large.size(), 0, 100000) == 0);
    assert(submitted.size() == before);
    submit(42); // Same slot must still be available after the oversized picture.
    assert(submitted.size() == before + 1 && submitted.back() == 42);

    active->input.capacity = 32;
    active->callbacks.onNeedInputBuffer(active, active->generation, &active->input, active->user);
    active->callbacks.onNeedInputBuffer(active, active->generation + 1000, &active->secondInput, active->user);
    large.resize(128);
    large.back() = 43;
    assert(video_decoder_submit(large.data(), large.size(), 0, 100000) == 0);
    submit(44);
    assert(submitted.size() == before + 3);
    assert(active->secondInput.bytes[127] == 43 && active->input.bytes[1] == 44);
}

static void check_keyframe_delivery() {
    auto slot = [] {
        active->callbacks.onNeedInputBuffer(active, active->generation, &active->input, active->user);
    };
    auto inter = [](uint8_t marker) {
        const uint8_t frame[] = {0x41, marker};
        assert(video_decoder_submit(frame, sizeof(frame), 0, 100000) == 0);
    };
    const size_t before = submitted.size();
    video_decoder_flush();
    // All packets arrive before the single input slot. The first IDR cannot fit.
    const std::vector<uint8_t> oversized(4097, 0x65);
    assert(video_decoder_submit(oversized.data(), oversized.size(), 0, 100000) == 0);
    inter(51);
    submit(52);
    inter(53);
    slot();
    assert(submitted.size() == before + 1 && submitted.back() == 52);
    slot();
    assert(submitted.size() == before + 2 && submitted.back() == 53);

    submit(54);
    video_decoder_flush();
    inter(55);
    slot();
    assert(submitted.size() == before + 2);
    submit(56); // consume the retained slot
    submit(57); // undelivered pre-pause keyframe
    video_decoder_pause();
    slot();
    video_decoder_resume();
    inter(58);
    assert(submitted.size() == before + 3 && submitted.back() == 56);
    submit(59);
    assert(submitted.size() == before + 4 && submitted.back() == 59);

    video_decoder_flush();
    submit(60);
    inter(61);
    reject_next_input = true;
    slot(); // codec rejects the first keyframe
    slot();
    assert(submitted.size() == before + 4);
    submit(62);
    assert(submitted.size() == before + 5 && submitted.back() == 62);
}

static void expect_access_unit(bool hevc, const std::vector<uint8_t>& packet,
                               const std::vector<uint8_t>& expected, uint32_t flags,
                               uint64_t presentation_ns = submitted.size() * 200000000ULL) {
    size_t before = submitted.size();
    assert(video_decoder_submit(packet.data(), packet.size(), hevc, presentation_ns) == 0);
    assert(std::strcmp(active->mime, hevc ? "video/hevc" : "video/avc") == 0);
    if (expected.empty()) {
        assert(submitted.size() == before);
        return;
    }
    assert(submitted.size() == before + 1);
    assert(active->input.attr.flags == flags);
    assert(active->input.attr.size == static_cast<int>(expected.size()));
    assert(std::memcmp(active->input.bytes.data(), expected.data(), expected.size()) == 0);
    active->callbacks.onNeedInputBuffer(active, active->generation, &active->input, active->user);
}

static void check_access_units(bool hevc) {
    const uint8_t aud = hevc ? 0x46 : 0x09;
    const uint8_t sps = hevc ? 0x42 : 0x67;
    const uint8_t pps = hevc ? 0x44 : 0x68;
    const uint8_t idr = hevc ? 0x26 : 0x65;
    const uint8_t delta = hevc ? 0x02 : 0x41;
    std::vector<uint8_t> config;
    if (hevc) config = {0, 0, 0, 1, 0x40, 1};
    config.insert(config.end(), {0, 0, 0, 1, sps, 1, 0, 0, 1, pps, 1});
    const std::vector<uint8_t> key = {0, 0, 1, aud, 1, 0, 0, 0, 1, idr, 1};
    const std::vector<uint8_t> inter = {0, 0, 1, delta, 1};

    expect_access_unit(hevc, inter, {}, 0); // first picture after a codec switch must be independently decodable
    expect_access_unit(hevc, config, config, AVCODEC_BUFFER_FLAGS_CODEC_DATA);
    expect_access_unit(hevc, inter, {}, 0); // parameter sets on their own cannot start playback
    auto prefixed_inter = config;
    prefixed_inter.insert(prefixed_inter.end(), inter.begin(), inter.end());
    expect_access_unit(hevc, prefixed_inter, config, AVCODEC_BUFFER_FLAGS_CODEC_DATA);
    expect_access_unit(hevc, key, key, AVCODEC_BUFFER_FLAGS_SYNC_FRAME);
    expect_access_unit(hevc, inter, inter, AVCODEC_BUFFER_FLAGS_NONE);
    auto prefixed_key = config;
    prefixed_key.insert(prefixed_key.end(), key.begin(), key.end());
    video_decoder_flush();
    expect_access_unit(hevc, prefixed_key, prefixed_key, AVCODEC_BUFFER_FLAGS_SYNC_FRAME);
}

// Optional FFmpeg fixtures from test_video_replay.py. Forward exactly the bytes
// handed to the codec so the caller can decode and compare every picture.
static void replay_access_units(const std::string& ext, bool hevc) {
    std::ifstream input("source." + ext, std::ios::binary);
    std::ifstream manifest(ext + ".packets");
    std::ofstream output("forwarded." + ext, std::ios::binary);
    assert(input && manifest && output);
    int width, height, fps;
    assert(manifest >> width >> height >> fps >> input_slot_size);
    assert(width > 0 && height > 0 && fps > 0 && input_slot_size > 0);
    assert(video_decoder_configure(width, height, fps, hevc) == 0);
    uint64_t picture_index = 0;
    int size, key;
    while (manifest >> size >> key) {
        assert(size > 0);
        std::vector<uint8_t> packet(size);
        assert(input.read(reinterpret_cast<char *>(packet.data()), size));
        auto flags = key ? AVCODEC_BUFFER_FLAGS_SYNC_FRAME : AVCODEC_BUFFER_FLAGS_NONE;
        const uint64_t elapsed_ns = picture_index++ * 1000000000ULL / fps;
        expect_access_unit(hevc, packet, packet, flags, 1000000000ULL + elapsed_ns);
        assert(active->input.attr.pts == static_cast<int64_t>(elapsed_ns / 1000));
        assert(output.write(reinterpret_cast<const char *>(active->input.bytes.data()), active->input.attr.size));
    }
    assert(manifest.eof() && input.peek() == std::char_traits<char>::eof());
}

int main(int argc, char **argv) {
    if (argc == 2 && std::strcmp(argv[1], "--replay") == 0) {
        assert(video_decoder_attach_surface_id(1) == 0);
        replay_access_units("hevc", true);
        replay_access_units("h264", false);
        video_decoder_destroy();
        return 0;
    }
    assert(argc == 1);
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
    assert(video_decoder_attach_surface_id(3) == 0);
    check_access_units(true);
    check_access_units(false);
    check_input_slot_capacity();
    check_keyframe_delivery();
    video_decoder_destroy();
    assert(destroyed == 4 && released_windows == 3);
    alarm(0);
    puts("PASS video teardown: synchronous callback drain, surface release, fresh input queue and clean rebind");
    puts("PASS video access units: AVC/HEVC codec switch, parameter sets, AUD-prefixed key and inter pictures");
    puts("PASS video input slots: oversized picture followed by a valid keyframe, and mixed slot capacities");
    puts("PASS keyframe delivery: accept a sync frame before dependent pictures, flush and resume discard stale input");
}
