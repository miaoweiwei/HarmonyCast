#include "cast_server.h"
#include <cstdio>
#include <cstring>

int vision5_receiver_main(int argc, char **argv);

// Keep the phone core alive between stops so process exit cannot close the
// test sender's socket or reset the listener on the receiver's behalf.
int main(int argc, char **argv) {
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
