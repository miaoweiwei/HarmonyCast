#ifndef FLOWCAST_MEDIA_SNAPSHOT_H
#define FLOWCAST_MEDIA_SNAPSHOT_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct MediaImage {
    uint64_t id;
    uint32_t width, height;
    std::vector<uint8_t> bytes;
};

struct MediaVideo {
    uint64_t id = 0, seek_revision = 0;
    std::string url;
    double start_fraction = 0, seek_seconds = 0, rate = 1;
};

struct MediaPlayback {
    uint64_t id = 0;
    double position = 0, duration = 0, rate = 0;
    bool ready = false;
};

struct MediaSnapshot {
    uint64_t revision = 0;
    std::shared_ptr<const MediaImage> photo, cover;
    std::string title, artist, album;
    int64_t position_ms = 0, duration_ms = 0;
    bool audio_active = false;
    MediaVideo video;
};

// Matching revisions return just the revision. Images are immutable across updates.
MediaSnapshot media_snapshot(uint64_t known_revision);
std::shared_ptr<const MediaImage> media_image(const void *bytes, size_t length);
void media_set_photo(std::shared_ptr<const MediaImage> photo);
void media_set_cover(std::shared_ptr<const MediaImage> cover);
enum MusicTextField : uint8_t { MusicTitle = 1, MusicArtist = 2, MusicAlbum = 4, MusicAllText = 7 };
void media_set_music_text(std::string title, std::string artist, std::string album,
                         uint64_t track_id = 0, uint8_t fields = MusicAllText);
void media_set_progress(int64_t position_ms, int64_t duration_ms);
void media_set_audio_active(bool active);
bool media_presenting();
void media_clear_music();
void media_clear();
uint64_t media_play_video(std::string url, double start_fraction, double start_seconds = -1);
bool media_seek_video(double seconds);
bool media_rate_video(double rate);
void media_stop_video();
void media_finish_video(uint64_t id);
void media_report_video(uint64_t id, double position, double duration, double rate, bool ready);
MediaPlayback media_playback();
#endif
