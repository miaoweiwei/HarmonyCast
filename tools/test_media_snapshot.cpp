#include "media_snapshot.h"
#include <cassert>
#include <cmath>

int main() {
    // 1x1 lossless PNG, generated from an actual RGB pixel.
    const uint8_t png[] = {
        137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,8,2,0,0,0,
        144,119,83,222,0,0,0,12,73,68,65,84,120,156,99,248,207,192,0,0,3,1,1,0,
        201,254,146,239,0,0,0,0,73,69,78,68,174,66,96,130
    };
    auto image = media_image(png,sizeof(png));
    assert(image && image->width == 1 && image->height == 1 && image->id);
    assert(!media_image(png, 9));
    assert(!media_image(png, 33));  // Complete IHDR with no pixels.
    assert(!media_image(png, sizeof(png)-2));
    auto big = image->bytes;
    big[16] = big[20] = 127;
    assert(!media_image(big.data(), big.size()));
    media_set_photo(image);
    auto snapshot = media_snapshot(0);
    assert(snapshot.photo == image && !media_snapshot(snapshot.revision).photo);
    media_set_photo(image);
    assert(media_snapshot(0).revision == snapshot.revision);
    media_set_audio_active(true);
    media_set_music_text("First", "Artist", "Album", 1);
    media_set_progress(5000,60000);
    media_set_cover(image);
    auto first = media_snapshot(0);
    assert(first.cover == image && first.position_ms == 5000);
    media_set_music_text("First", "Artist", "Album", 2);
    assert(!media_snapshot(0).cover && media_snapshot(0).duration_ms <= 0);
    auto a = media_play_video("https://example.org/a.mp4",0.25);
    assert(a && media_seek_video(12) && media_rate_video(0));
    assert(media_snapshot(0).video.seek_seconds == 12 && !media_snapshot(0).photo);
    auto b = media_play_video("https://example.org/b.mp4",0);
    media_report_video(a,80,100,1,true);
    media_finish_video(a);
    assert(media_playback().id == b && !media_playback().ready);
    auto before = media_snapshot(0).revision;
    media_report_video(b,6,45,1,true);
    assert(media_snapshot(0).revision == before && media_playback().position == 6);
    media_report_video(b,NAN,45,1,true);
    assert(media_playback().position == 6);
    media_set_photo(image);
    assert(!media_playback().id);
    media_clear();
    assert(!media_snapshot(0).photo && media_snapshot(0).title.empty());
    assert(!media_rate_video(1));
}
