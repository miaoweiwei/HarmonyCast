#include <cassert>
#include <cstdio>
#include <map>
#include <string>
#include "../entry/src/main/cpp/video_decoder.cpp"

extern "C" {
const char *OH_MD_KEY_WIDTH = "width";
const char *OH_MD_KEY_HEIGHT = "height";
const char *OH_MD_KEY_VIDEO_PIC_WIDTH = "picture_width";
const char *OH_MD_KEY_VIDEO_PIC_HEIGHT = "picture_height";
const char *OH_MD_KEY_VIDEO_CROP_LEFT = "crop_left";
const char *OH_MD_KEY_VIDEO_CROP_RIGHT = "crop_right";
const char *OH_MD_KEY_VIDEO_CROP_TOP = "crop_top";
const char *OH_MD_KEY_VIDEO_CROP_BOTTOM = "crop_bottom";
int OH_LOG_Print(LogType, LogLevel, unsigned int, const char *, const char *, ...) { return 0; }
}
static std::map<std::string, int32_t> values;
extern "C" bool OH_AVFormat_GetIntValue(OH_AVFormat *, const char *key, int32_t *out) {
    auto it = values.find(key);
    if (it == values.end()) return false;
    *out = it->second;
    return true;
}
static void expect(int w, int h) {
    on_stream_changed(g_vd.codec, reinterpret_cast<OH_AVFormat *>(1), nullptr);
    int a = -1, b = -1;
    video_decoder_get_stats(nullptr, &a, &b, nullptr);
    assert(a == w && b == h);
    assert(g_vd.width == 3840 && g_vd.height == 2160);
}
int main() {
    g_vd.codec = reinterpret_cast<OH_AVCodec *>(1);
    g_vd.width = 3840; g_vd.height = 2160;
    values = {{"width", 2944}, {"height", 1632}, {"picture_width", 2880}, {"picture_height", 1620}};
    expect(2880, 1620); // picture != requested mode != padded buffer
    values = {{"width", 2944}, {"height", 1632}, {"crop_left", 8}, {"crop_top", 4},
              {"crop_right", 2887}, {"crop_bottom", 1623}};
    expect(2880, 1620); // inclusive crop endpoints and nonzero origin
    values["crop_right"] = 7;
    expect(0, 0); // reject an invalid rectangle instead of publishing padding
    values = {{"width", 2944}, {"height", 1632}};
    expect(0, 0); // no claimed actual size until the codec supplies one
    values = {{"picture_width", 1920}, {"picture_height", 1080}};
    expect(1920, 1080); // next stream replaces the complete pair
    puts("PASS video dimensions: visible picture, inclusive crop fallback, unknown/invalid sizes, allocation hints preserved");
}
