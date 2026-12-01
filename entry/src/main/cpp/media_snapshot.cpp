#include "media_snapshot.h"

#include <utility>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace {
constexpr size_t max_bytes = 8 * 1024 * 1024;
constexpr uint64_t max_pixels = 16 * 1024 * 1024;
std::atomic<uint64_t> next_image{1};
std::mutex state_mutex;
MediaSnapshot state;
uint64_t track = 0, next_video = 1;
MediaPlayback playback;

uint32_t read32(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

bool image_size(const uint8_t *p, size_t len, uint32_t &w, uint32_t &h) {
    static const uint8_t png[] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (len >= 33 && !memcmp(p, png, sizeof(png)) &&
        read32(p + 8) == 13 && !memcmp(p + 12, "IHDR", 4)) {
        w = read32(p + 16);
        h = read32(p + 20);
        // Walk chunk lengths without reading compressed pixels.
        bool has_data = false;
        for (size_t offset = 33; len - offset >= 12;) {
            const size_t size = read32(p + offset);
            if (size > len - offset - 12) return false;
            const auto type = p + offset + 4;
            if (!memcmp(type, "IDAT", 4) && size) has_data = true;
            if (!memcmp(type, "IEND", 4)) return has_data && size == 0;
            offset += size + 12;
        }
        return false;
    }
    if (len < 4 || p[0] != 0xff || p[1] != 0xd8) return false;
    size_t offset = 2;
    while (offset < len && p[offset] == 0xff) {
        while (offset < len && p[offset] == 0xff) ++offset;
        if (len - offset < 3) break;
        int marker = p[offset++];
        if (marker == 0xd9) break;
        size_t size = (size_t(p[offset]) << 8) | p[offset + 1];
        if (size < 2 || size > len - offset) break;
        if (marker == 0xda) {
            // At least one scan with entropy data, followed by end-of-image.
            return w && h && size >= 6 && len - offset - size > 2 &&
                   p[len - 2] == 0xff && p[len - 1] == 0xd9;
        }
        // Baseline, extended sequential and progressive JPEG frame headers.
        if (marker >= 0xc0 && marker <= 0xc2 && size >= 8) {
            h = (uint32_t(p[offset + 3]) << 8) | p[offset + 4];
            w = (uint32_t(p[offset + 5]) << 8) | p[offset + 6];
        }
        offset += size;
    }
    return false;
}

bool has_music() {
    return state.audio_active || track || state.cover || !state.title.empty() ||
           !state.artist.empty() || !state.album.empty() || state.duration_ms || state.position_ms;
}

void clear_music_locked() {
    state.audio_active = false;
    track = 0;
    state.cover.reset();
    state.title.clear();
    state.album.clear();
    state.artist.clear();
    state.duration_ms = state.position_ms = 0;
}

void clear_video_locked() {
    state.video = {};
    playback = {};
}
}

std::shared_ptr<const MediaImage> media_image(const void *bytes, size_t length) {
    if (!bytes || !length || length > max_bytes) return {};
    auto data = static_cast<const uint8_t *>(bytes);
    uint32_t w = 0, h = 0;
    if (!image_size(data, length, w, h) || !w || !h || uint64_t(w) * h > max_pixels ||
        w > 16384 || h > 16384) return {};
    auto image = std::make_shared<MediaImage>();
    image->id = next_image.fetch_add(1, std::memory_order_relaxed);
    image->width = w;
    image->height = h;
    image->bytes.assign(data, data + length);
    return image;
}

MediaSnapshot media_snapshot(uint64_t known_revision) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (state.revision != known_revision) return state;
    MediaSnapshot unchanged;
    unchanged.revision = state.revision;
    return unchanged;
}

void media_set_photo(std::shared_ptr<const MediaImage> photo) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (photo == state.photo) return;
    if (photo) {
        clear_video_locked();
        clear_music_locked();
    }
    state.photo = std::move(photo);
    ++state.revision;
}

void media_set_audio_active(bool active) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (active == state.audio_active) return;
    if (active) {
        state.photo.reset();
        clear_video_locked();
    }
    state.audio_active = active;
    ++state.revision;
}

void media_set_music_text(std::string title, std::string artist, std::string album,
                         uint64_t track_id, uint8_t fields) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (state.photo || state.video.id) return;
    const bool new_title = (fields & MusicTitle) && !title.empty() && !state.title.empty() && title != state.title;
    const bool new_track = (track_id && track) ? track_id != track : new_title;
    if (new_track) {
        state.cover.reset();
        state.duration_ms = state.position_ms = 0;
    } else {
        // Senders can publish one updated field and repeat the track ID separately.
        if (!(fields & MusicTitle)) title = state.title;
        if (!(fields & MusicArtist)) artist = state.artist;
        if (!(fields & MusicAlbum)) album = state.album;
        if (!track_id) track_id = track;
        if (track_id == track && title == state.title && artist == state.artist && album == state.album) return;
    }
    track = track_id;
    state.title = std::move(title);
    state.artist = std::move(artist);
    state.album = std::move(album);
    ++state.revision;
}

void media_set_progress(int64_t position_ms, int64_t duration_ms) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (state.photo || state.video.id) return;
    if (position_ms == state.position_ms && duration_ms == state.duration_ms) return;
    state.position_ms = position_ms;
    state.duration_ms = duration_ms;
    ++state.revision;
}

void media_set_cover(std::shared_ptr<const MediaImage> cover) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (state.photo || state.video.id) return;
    if (state.cover == cover) return;
    state.cover = std::move(cover);
    ++state.revision;
}

bool media_presenting() {
    std::lock_guard<std::mutex> lock(state_mutex);
    return state.audio_active || state.photo || state.video.id;
}

void media_clear_music() {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!has_music()) return;
    clear_music_locked();
    ++state.revision;
}

void media_clear() {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!state.photo && !state.video.id && !has_music()) return;
    clear_music_locked();
    clear_video_locked();
    state.photo.reset();
    ++state.revision;
}

uint64_t media_play_video(std::string url, double start_fraction, double start_seconds) {
    if (url.empty() || !std::isfinite(start_fraction) || start_fraction < 0 || start_fraction > 1 ||
        !std::isfinite(start_seconds) || (start_seconds < 0 && start_seconds != -1)) return 0;
    std::lock_guard<std::mutex> lock(state_mutex);
    clear_music_locked();
    state.photo.reset();
    clear_video_locked();
    state.video.url = std::move(url);
    state.video.start_fraction = start_fraction;
    if (start_seconds >= 0) {
        state.video.seek_revision = 1;
        state.video.seek_seconds = start_seconds;
    }
    state.video.id = playback.id = next_video++;
    ++state.revision;
    return playback.id;
}

bool media_seek_video(double seconds) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!state.video.id || !std::isfinite(seconds) || seconds < 0) return false;
    state.video.seek_seconds = seconds;
    ++state.video.seek_revision;
    ++state.revision;
    return true;
}

bool media_rate_video(double rate) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!state.video.id || (rate != 1 && rate != 0)) return false;
    if (rate != state.video.rate) {
        state.video.rate = rate;
        ++state.revision;
    }
    return true;
}

void media_stop_video() {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!state.video.id) return;
    clear_video_locked();
    ++state.revision;
}

void media_finish_video(uint64_t id) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!id || id != state.video.id) return;
    clear_video_locked();
    ++state.revision;
}

void media_report_video(uint64_t id, double position, double duration, double rate, bool ready) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!id || id != playback.id || !std::isfinite(position) || !std::isfinite(duration) ||
        position < 0 || duration < 0 || (rate != 0 && rate != 1)) return;
    playback = {id, position, duration, rate, ready};
}

MediaPlayback media_playback() {
    std::lock_guard<std::mutex> lock(state_mutex);
    return playback;
}
