#include "cast_server.h"
#include "media_snapshot.h"
#include <cstdio>
#include <cstring>

extern "C" {
#include "raop.h"
void test_music_transport(raop_callbacks_t *);
}
void install_callbacks(raop_callbacks_t *);

extern "C" int test_music_snapshot(const char *title, int cover, int position_ms, int duration_ms, bool active) {
    const auto state = media_snapshot(0);
    return state.title == title && (state.cover ? 1 : 0) == cover && state.position_ms == position_ms &&
           state.duration_ms == duration_ms && state.audio_active == active;
}

void test_direct_video();
int vision5_receiver_main(int argc, char **argv);

// Keep the phone core alive between stops so process exit cannot close the
// test sender's socket or reset the listener on the receiver's behalf.
int main(int argc, char **argv) {
    if (argc == 2 && !std::strcmp(argv[1], "--music-transport")) {
        raop_callbacks_t callbacks{};
        install_callbacks(&callbacks);
        test_music_transport(&callbacks);
        return 0;
    }
    if (argc == 2 && !std::strcmp(argv[1], "--direct-video")) {
        test_direct_video();
        return 0;
    }
    if (argc != 3 || std::strcmp(argv[1], "--phone") != 0) return vision5_receiver_main(argc, argv);
    cast_config_t config{};
    config.name = "Loopback Phone";
    config.mac = "02:48:43:00:00:01";
    config.keyfile = argv[2];
    config.width = 1920;
    config.height = 1080;
    config.refresh_rate = config.max_fps = 60;
    int command;
    while ((command = std::getchar()) != EOF) {
        switch (command) {
        case 's':
            if (cast_start(&config) != 0) return 1;
            std::printf("%d\n", cast_get_http_port());
            break;
        case 'p': {
            const auto photo = media_snapshot(0).photo;
            std::printf("%u\n", photo ? photo->width : 0);
            break;
        }
        case 'v': {
            const auto video = media_snapshot(0).video;
            if (video.id) media_report_video(video.id, 7.5, 60, video.rate, true);
            std::printf("%d\n", video.id ? 1 : 0);
            break;
        }
        case 'u':
            std::puts(media_snapshot(0).video.url.c_str());
            break;
        case 'i':
            std::printf("%d\n", cast_stop_if_idle());
            break;
        case 'h':
            cast_stop();
            std::printf("%d\n", cast_is_running());
            break;
        default:
            return 2;
        }
        std::fflush(stdout);
    }
    return cast_is_running() ? 3 : 0;
}
