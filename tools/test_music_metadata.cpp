#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include "media_snapshot.h"
#include "../entry/src/main/cpp/cast_server.cpp"

extern "C" void cast_notify_log(int, const char *) {}
extern "C" void cast_notify_audio_format(const cast_audio_format_t *) {}

static std::string item(const char code[5], const std::string &data) {
    std::string result(code, 4);
    uint32_t len = static_cast<uint32_t>(data.size());
    for (int shift : {24, 16, 8, 0}) result.push_back(static_cast<char>(len >> shift));
    return result + data;
}
static void tags(const std::string &body) {
    cb_audio_set_metadata(nullptr, body.data(), static_cast<int>(body.size()));
}
static MediaSnapshot state() { return media_snapshot(UINT64_MAX); }

int main() {
    bool screen = false;
    for (unsigned bit : {15u, 20u, 23u, 25u, 32u}) assert(music_format(uint64_t(1) << bit).rate == 48000);
    assert(music_format(uint64_t(1) << 32).channels == 1);
    assert(music_format(uint64_t(1) << 22).rate == 44100);
    assert(music_format(0).rate == 44100);
    cb_audio_get_format(nullptr, nullptr, nullptr, screen, 48000, 2);
    assert(state().audio_active);
    const uint8_t png[] = {
        137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,8,2,0,0,0,
        144,119,83,222,0,0,0,12,73,68,65,84,120,156,99,248,207,192,0,0,3,1,1,0,
        201,254,146,239,0,0,0,0,73,69,78,68,174,66,96,130
    };
    cb_audio_set_coverart(nullptr, png, sizeof(png));
    assert(state().cover && state().cover->bytes.size() == sizeof(png));
    auto first = item("miid", std::string("\0\0\0\1", 4)) + item("minm", "流光") +
                 item("asar", "Artist") + item("asal", "Album");
    tags(item("mlit", first));
    assert(state().title == "流光" && state().artist == "Artist" && state().album == "Album");
    uint32_t start = UINT32_MAX - 1000, current = start + 48000u, end = start + 144000u;
    cb_audio_set_progress(nullptr, &start, &current, &end);
    assert(state().position_ms == 1000 && state().duration_ms == 3000);
    auto revision = state().revision;
    tags(item("mlit", first + "x"));
    tags(item("abcd", "ignored"));
    tags(item("minm", std::string("\xff", 1)));
    tags(item("minm", std::string(FLOWCAST_MUSIC_TAG_LIMIT, 'a')));
    cb_audio_set_coverart(nullptr, png, 4);
    assert(state().revision == revision);
    tags(item("mlit", first));
    assert(state().position_ms == 1000);
    tags(item("mlit", item("asal", "Deluxe")));
    assert(state().album == "Deluxe" && state().artist == "Artist" && state().title == "流光");
    assert(state().cover && state().position_ms == 1000);
    revision = state().revision;
    tags(item("miid", std::string("\0\0\0\1", 4)));
    assert(state().revision == revision);
    tags(item("miid", std::string("\0\0\0\2", 4)));
    assert(state().position_ms == 0 && state().album.empty() && state().artist.empty() &&
           state().title.empty() && !state().cover && state().audio_active);
    tags(item("minm", "流光"));
    assert(state().title == "流光");
    cb_audio_set_coverart(nullptr, png, sizeof(png));
    cb_audio_set_coverart(nullptr, nullptr, 0);
    assert(!state().cover);
    std::string long_title(1023, 'a');
    tags(item("minm", long_title + "光"));
    assert(state().title == long_title);
    current = start - 48000;
    cb_audio_set_progress(nullptr, &start, &current, &end);
    assert(state().position_ms == 0 && state().duration_ms == 3000);
    current = end + 48000;
    cb_audio_set_progress(nullptr, &start, &current, &end);
    assert(state().position_ms == 3000);
    cb_audio_stop_coverart_rendering(nullptr);
    assert(!state().audio_active && state().title.empty() && state().duration_ms == 0);
    screen = true;
    cb_audio_get_format(nullptr, nullptr, nullptr, screen, 48000, 2);
    tags(item("minm", "mirror audio"));
    assert(!state().audio_active && state().title.empty());
    puts("PASS music metadata, track changes, negotiated-rate progress and audio teardown");
}
