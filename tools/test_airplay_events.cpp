#include "airplay_events.h"
#include "uxplay-lib/logger.h"
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
extern "C" void logger_log(logger_t *, int, const char *, ...) {}
int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) return 2;
    std::ifstream input(argv[1], std::ios::binary);
    std::string descriptor((std::istreambuf_iterator<char>(input)), {});
    if (descriptor.empty()) return 3;
    int owner = 0;
    void *logger = reinterpret_cast<void *>(1);
    if (argc == 2) airplay_events_set_display(&owner, logger, descriptor.data(), descriptor.size());
    unsigned short port = airplay_events_offer(&owner, "127.0.0.1", logger);
    if (!port) return 4;
    std::cout << "PORT " << port << std::endl;
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line == "QUIT") break;
        if (line == "INFO") {
            airplay_events_set_display(&owner, logger, descriptor.data(), descriptor.size());
            std::cout << "INFO OK" << std::endl;
        } else if (line == "REOPEN") {
            airplay_events_owner_ended(&owner);
            unsigned short next = airplay_events_offer(&owner, "127.0.0.1", logger);
            airplay_events_set_display(&owner, logger, descriptor.data(), descriptor.size());
            std::cout << "PORT " << next << std::endl;
        } else if (line == "END") {
            airplay_events_owner_ended(&owner);
            std::cout << "END OK" << std::endl;
        } else if (line == "STATE") {
            airplay_event_status_t s{}; airplay_events_get_status(&s);
            std::cout << "STATE " << s.ready << ' ' << s.busy << ' ' << s.status << ' '
                << s.request_width << ' ' << s.request_height << ' ' << s.ack_width << ' '
                << s.ack_height << ' ' << s.request_id << ' ' << s.completed_id << ' ' << s.session << ' ' << s.close_count << ' ' << s.close_session << ' '
                << s.close_reason << ' ' << s.close_errno << ' ' << s.close_bytes << ' ' << s.close_kind << std::endl;
        } else {
            std::istringstream args(line); std::string command; int width = 0, height = 0;
            args >> command >> width >> height;
            if (command != "UPDATE") return 5;
            std::cout << "QUEUE " << airplay_events_request(width, height) << std::endl;
        }
    }
    airplay_events_owner_ended(&owner);
    airplay_events_shutdown();
}
