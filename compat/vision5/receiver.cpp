#include "cast_server.h"
#include "cast_bridge.h"
#include "airplay_events.h"
#include "audio_renderer.h"
#include "audio.h"
#include "media_snapshot.h"

#include <arpa/inet.h>
#include <algorithm>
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
#include <sys/time.h>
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

bool send_u32(uint32_t value) {
    value = htonl(value);
    return send_bytes(&value, sizeof(value));
}

bool send_u64(uint64_t value) {
    return send_u32(value >> 32) && send_u32(static_cast<uint32_t>(value));
}

bool send_double(double value) {
    uint64_t bits;
    static_assert(sizeof(value) == sizeof(bits));
    std::memcpy(&bits, &value, sizeof(bits));
    return send_u64(bits);
}

bool send_text(const std::string &value) {
    return send_u32(value.size()) && send_bytes(value.data(), value.size());
}

constexpr size_t artwork_chunk_bytes = 32768;

bool send_artwork_chunks(const std::shared_ptr<const MediaImage> &image, uint64_t previous_id, int type) {
    if (!image || image->id == previous_id || image->bytes.size() <= artwork_chunk_bytes) return true;
    const size_t size = image->bytes.size();
    for (size_t offset = 0; offset < size; offset += artwork_chunk_bytes) {
        // Mirror, PCM and control packets can be delivered between complete artwork chunks.
        std::lock_guard<std::mutex> lock(bridge_lock);
        const size_t remaining = size - offset;
        if (!send_header(type, size, offset, image->id) ||
            !send_bytes(image->bytes.data() + offset, std::min(artwork_chunk_bytes, remaining))) return false;
    }
    return true;
}

bool send_artwork(const std::shared_ptr<const MediaImage> &image, uint64_t previous_id) {
    if (!image) return send_u64(0) && send_u32(0);
    if (!send_u64(image->id)) return false;
    if (image->id == previous_id || image->bytes.size() > artwork_chunk_bytes) return send_u32(UINT32_MAX);
    return send_u32(image->bytes.size()) && send_bytes(image->bytes.data(), image->bytes.size());
}

// Only the control reader polls media. Mirror and PCM callbacks do not copy artwork.
void send_media(uint64_t &revision, uint64_t &photo, uint64_t &cover) {
    auto m = media_snapshot(revision);
    if (m.revision == revision) return;
    if (!send_artwork_chunks(m.photo, photo, -9) || !send_artwork_chunks(m.cover, cover, -10)) return;
    std::lock_guard<std::mutex> lock(bridge_lock);
    if (!send_header(-8, m.audio_active, 0, m.revision) ||
        !send_artwork(m.photo, photo) || !send_artwork(m.cover, cover) ||
        !send_text(m.title) || !send_text(m.artist) || !send_text(m.album) || !send_text(m.video.url) ||
        !send_u64(m.position_ms) || !send_u64(m.duration_ms) || !send_u64(m.video.id) ||
        !send_u64(m.video.seek_revision) || !send_double(m.video.start_fraction) ||
        !send_double(m.video.seek_seconds) || !send_double(m.video.rate)) return;
    revision = m.revision;
    photo = m.photo ? m.photo->id : 0;
    cover = m.cover ? m.cover->id : 0;
}

bool read_control(void *data, size_t length) {
    char *next = static_cast<char *>(data);
    while (length) {
        const ssize_t count = recv(bridge_socket, next, length, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        next += count;
        length -= count;
    }
    return true;
}

uint64_t read_u64(const uint32_t *words) {
    return (static_cast<uint64_t>(ntohl(words[0])) << 32) | ntohl(words[1]);
}

double read_double(const uint32_t *words) {
    uint64_t bits = read_u64(words);
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void handle_controls(const char *keyfile) {
    uint32_t words[3];
    uint64_t revision = 0, photo = 0, cover = 0;
    while (read_control(words, sizeof(words))) {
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
        case 7:
            send_media(revision, photo, cover);
            break;
        case 8: {
            uint32_t report[7];
            if (!read_control(report, sizeof(report))) return;
            media_report_video(read_u64(words + 1), read_double(report), read_double(report + 2),
                               read_double(report + 4), ntohl(report[6]) != 0);
            break;
        }
        case 9:
            media_finish_video(read_u64(words + 1));
            break;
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
    const timeval write_timeout{5, 0};
    if (setsockopt(bridge_socket, SOL_SOCKET, SO_SNDTIMEO, &write_timeout, sizeof(write_timeout)) != 0) return 3;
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
