#include "cast_server.h"
#include "cast_bridge.h"
#include "airplay_events.h"
#include "audio_renderer.h"
#include "audio.h"

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/socket.h>
#include <unistd.h>

namespace {
int bridge_socket = -1;
std::mutex bridge_lock;
bool ready = false;
int video_width = 0;
int video_height = 0;

bool send_bytes(const void *data, size_t length) {
    const auto *next = static_cast<const char *>(data);
    while (length > 0) {
        const ssize_t sent = send(bridge_socket, next, length, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) {
            ready = false;
            shutdown(bridge_socket, SHUT_RDWR);
            return false;
        }
        next += sent;
        length -= sent;
    }
    return true;
}

// Called under bridge_lock so concurrent video, audio and control replies cannot interleave.
bool send_header(int type, int first, int second, uint64_t extra = 0) {
    const uint32_t header[] = {
        htonl(type), htonl(first), htonl(second), htonl(extra >> 32),
        htonl(static_cast<uint32_t>(extra))
    };
    return ready && send_bytes(header, sizeof(header));
}

void send_stats(bool include_name) {
    int requested_w, requested_h, offered_w, offered_h, clients, video, audio;
    cast_get_display_sizes(&requested_w, &requested_h, &offered_w, &offered_h);
    cast_get_stats(&clients, &video, &audio, nullptr, nullptr, nullptr);
    airplay_event_status_t events{};
    airplay_events_get_status(&events);
    char name[CAST_SERVICE_NAME_CAPACITY] = {};
    const int discovery_state = cast_get_discovery(name);
    const int idle_for_restart = cast_is_idle_for_restart();
    const auto name_length = include_name ? static_cast<uint32_t>(std::strlen(name)) : 0U;
    uint32_t values[] = {
        static_cast<uint32_t>(requested_w), static_cast<uint32_t>(requested_h),
        static_cast<uint32_t>(offered_w), static_cast<uint32_t>(offered_h),
        static_cast<uint32_t>(events.ready), static_cast<uint32_t>(events.busy),
        events.completed_id, static_cast<uint32_t>(events.status),
        static_cast<uint32_t>(clients), static_cast<uint32_t>(video), static_cast<uint32_t>(audio), name_length
    };
    for (auto &value : values) value = htonl(value);
    std::lock_guard<std::mutex> lock(bridge_lock);
    if (send_header(-1, discovery_state, idle_for_restart, events.session) && send_bytes(values, sizeof(values)) && name_length > 0) {
        send_bytes(name, name_length);
    }
}

void send_pairing_pin() {
    char pin[5] = {};
    const size_t length = cast_copy_pairing_pin(pin) ? 4 : 0;
    std::lock_guard<std::mutex> lock(bridge_lock);
    if (send_header(-5, static_cast<int>(length), 0) && length) send_bytes(pin, length);
}

void handle_controls(const char *keyfile) {
    uint32_t words[3];
    while (true) {
        size_t received = 0;
        while (received < sizeof(words)) {
            const ssize_t count = recv(bridge_socket, reinterpret_cast<char *>(words) + received,
                                       sizeof(words) - received, 0);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) return;
            received += count;
        }
        const int x = ntohl(words[1]), y = ntohl(words[2]);
        switch (ntohl(words[0])) {
        case 1:
            cast_set_display_size(x, y);
            break;
        case 2: {
            const int result = airplay_events_request(x, y);
            std::lock_guard<std::mutex> lock(bridge_lock);
            send_header(-4, result, 0);
            break;
        }
        case 3:
            audio_renderer_set_enabled(x != 0);
            break;
        case 4:
            send_stats(x == 1);
            if (y == 1) send_pairing_pin();
            break;
        case 5: {
            const int cleared = cast_clear_paired_devices(keyfile);
            std::lock_guard<std::mutex> lock(bridge_lock);
            send_header(-6, x, cleared);
            break;
        }
        case 6: {
            const int stopped = cast_stop_if_idle();
            std::lock_guard<std::mutex> lock(bridge_lock);
            send_header(-7, x, stopped);
            break;
        }
        default:
            return;
        }
    }
}
}

void tv_send_pcm(const uint8_t *pcm, int bytes, int rate, int channels, uint64_t) {
    std::lock_guard<std::mutex> lock(bridge_lock);
    if (send_header(-2, bytes, rate, channels)) send_bytes(pcm, bytes);
}

void tv_send_audio_flush() {
    std::lock_guard<std::mutex> lock(bridge_lock);
    send_header(-3, 0, 0);
}

extern "C" {
void cast_notify_video_info(const cast_video_info_t *video) {
    std::lock_guard<std::mutex> lock(bridge_lock);
    video_width = video->width;
    video_height = video->height;
}

void cast_notify_video_frame(const unsigned char *data, int size, int hevc, uint64_t pts) {
    if (hevc || size <= 0 || size > 8000000) return;
    std::lock_guard<std::mutex> lock(bridge_lock);
    if (send_header(size, video_width, video_height, pts)) send_bytes(data, size);
}

void cast_notify_conn_count(int count) {
    std::lock_guard<std::mutex> lock(bridge_lock);
    send_header(0, count, 0);
}

void cast_notify_video_flush() {}
void cast_notify_video_pause() {}
void cast_notify_video_resume() {}
void cast_notify_client(const char *, const char *, const char *) {}
void cast_notify_pin(const char *) {}
void cast_notify_mirror_running(int) {}
void cast_notify_log(int level, const char *message) {
    if (level <= 4) fprintf(stderr, "%s\n", message);
}
}

int main(int argc, char **argv) {
    if (argc < 8 || argc > 10) return 2;
    cast_config_t config{};
    config.keyfile = argv[2];
    config.name = argv[3];
    config.mac = argv[4];
    config.width = std::atoi(argv[5]);
    config.height = std::atoi(argv[6]);
    if (config.width < 1 || config.height < 1 || config.width > 4096 || config.height > 4096) return 2;
    config.audio_enabled = std::atoi(argv[7]) != 0;
    // The shared AirPlay display profile caps targets above 1080p at 30 fps
    // for both initial negotiation and live changes. The TV panel runs at 60 Hz.
    if (argc == 10) {
        if (std::strlen(argv[9]) != 1 || argv[9][0] < '0' || argv[9][0] > '2') return 2;
        config.pin = argv[9][0] - '0';
    }
    config.max_fps = argc >= 9 && std::strcmp(argv[8], "60") == 0 ? 60 : 30;
    config.refresh_rate = config.max_fps;
    config.log_level = 4;

#ifdef __linux__
    prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
    bridge_socket = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    destination.sin_port = htons(std::atoi(argv[1]));
    if (connect(bridge_socket, reinterpret_cast<sockaddr *>(&destination), sizeof(destination))) return 3;
    const int no_delay = 1;
    if (setsockopt(bridge_socket, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay)) != 0)
        std::perror("loopback bridge TCP_NODELAY");
    if (cast_start(&config) != 0) return 4;
    {
        std::lock_guard<std::mutex> lock(bridge_lock);
        char name[CAST_SERVICE_NAME_CAPACITY];
        cast_copy_service_name(name);
        const uint32_t length = std::strlen(name);
        const uint32_t header[] = {htonl(cast_get_http_port()), htonl(length)};
        ready = send_bytes(header, sizeof(header)) && send_bytes(name, length);
    }
    handle_controls(config.keyfile);
    {
        std::lock_guard<std::mutex> lock(bridge_lock);
        ready = false;
    }
    cast_stop();
    close(bridge_socket);
    return 0;
}
