#ifndef FLOWCAST_MUSIC_METADATA_H
#define FLOWCAST_MUSIC_METADATA_H

#define FLOWCAST_MUSIC_TAG_LIMIT (64 * 1024)
#define FLOWCAST_COVER_LIMIT (8 * 1024 * 1024)

#include <stdint.h>

typedef struct { unsigned int rate, channels; } music_audio_format;

// A SETUP stream names one AirPlay audio format. Capability masks that
// contain several bits do not identify a single sample clock.
static inline music_audio_format music_format(uint64_t format) {
    music_audio_format result = {44100, 2};
    if (!format || (format & (format - 1))) return result;
    unsigned bit = 0;
    while (format > 1) { ++bit; format >>= 1; }
    if (bit >= 2 && bit <= 17) {
        static const unsigned rates[] = {8000, 16000, 24000, 32000, 44100, 44100, 48000, 48000};
        result.rate = rates[(bit - 2) / 2];
        result.channels = 1 + (bit & 1);
    } else if (bit == 20 || bit == 21 || bit == 23 || bit == 25) {
        result.rate = 48000;
    } else if (bit == 26 || bit == 27 || bit == 31 || bit == 32) {
        result.channels = 1;
        result.rate = bit == 26 ? 16000 : bit == 27 ? 24000 : bit == 31 ? 44100 : 48000;
    }
    return result;
}

#ifdef __cplusplus
#include "media_snapshot.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>

namespace music {
struct Tags {
    std::string title, artist, album;
    uint64_t track_id = 0;
    uint8_t text_fields = 0;
};

inline bool text(const uint8_t *p, size_t length, std::string &out) {
    size_t retained = 0;
    for (size_t i = 0; i < length;) {
        uint8_t lead = p[i];
        size_t width;
        if (lead < 0x80) width = 1;
        else if (lead >= 0xc2 && lead <= 0xdf) width = 2;
        else if (lead >= 0xe0 && lead <= 0xef) width = 3;
        else if (lead >= 0xf0 && lead <= 0xf4) width = 4;
        else return false;
        if (width > length - i) return false;
        for (size_t k = 1; k < width; ++k) if ((p[i + k] & 0xc0) != 0x80) return false;
        if ((lead == 0xe0 && p[i + 1] < 0xa0) || (lead == 0xed && p[i + 1] >= 0xa0) ||
            (lead == 0xf0 && p[i + 1] < 0x90) || (lead == 0xf4 && p[i + 1] >= 0x90)) return false;
        i += width;
        if (i <= 1024) retained = i;
    }
    out.assign(reinterpret_cast<const char *>(p), retained);
    for (char &c : out) if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    return true;
}

inline bool fields(const uint8_t *p, size_t remaining, unsigned depth, unsigned &budget, Tags &result) {
    while (remaining > 0) {
        if (remaining < 8 || !budget) return false;
        --budget;
        const uint8_t *value = p + 8;
        uint32_t size = (uint32_t(p[4]) << 24) | (uint32_t(p[5]) << 16) | (uint32_t(p[6]) << 8) | p[7];
        if (size > remaining - 8) return false;
        auto tag = [p](const char *name) { return std::memcmp(p, name, 4) == 0; };
        if (tag("mlit") || tag("mlcl") || tag("mdcl") || tag("cmst")) {
            if (depth == 8 || !fields(value, size, depth + 1, budget, result)) return false;
        } else if (tag("minm") || tag("asar") || tag("asal")) {
            auto &target = tag("minm") ? result.title : tag("asar") ? result.artist : result.album;
            if (!text(value, size, target)) return false;
            result.text_fields |= tag("minm") ? MusicTitle : tag("asar") ? MusicArtist : MusicAlbum;
        } else if ((tag("mper") && size == 8) || (tag("miid") && size == 4 && !result.track_id)) {
            uint64_t id = 0;
            for (size_t i = 0; i < size; ++i) id = (id << 8) | value[i];
            if (id) {
                result.track_id = id;
            }
        }
        remaining -= 8 + size;
        p = value + size;
    }
    return true;
}

inline bool parse(const void *data, size_t size, Tags &result) {
    if (!data || !size || size > FLOWCAST_MUSIC_TAG_LIMIT) return false;
    unsigned budget = 512;
    return fields(static_cast<const uint8_t *>(data), size, 0, budget, result) && (result.text_fields || result.track_id);
}
} // namespace music
#endif
#endif
