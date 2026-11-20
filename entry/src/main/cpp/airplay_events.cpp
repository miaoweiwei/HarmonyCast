// Native AirPlay event client. Only the admitted control peer may connect.
// A user request queues one updateDisplayInfo; there are no timers or auto retries.
#include "airplay_events.h"
extern "C" {
#include "uxplay-lib/logger.h"
#include <plist/plist.h>
}
#include <arpa/inet.h>
#include <sys/socket.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef __OHOS__
#include <hilog/log.h>
#endif

namespace {
using Clock = std::chrono::steady_clock;
class Events {
public:
    logger_t *logger;
    std::mutex lock;
    std::atomic<bool> stop{false};
    std::thread worker;
    int listener = -1;
    unsigned short port = 0;
    void *owner = nullptr, *display_owner = nullptr;
    unsigned generation = 0, serial = 0;
    std::string peer, display, pending;
    bool inflight = false;
    unsigned configured_fps = 60, configured_refresh = 60;
    airplay_event_status_t state{}, last_close{};
    // Caller holds lock. Keep this evidence across control-owner replacement.
    void note_close(unsigned g, int reason, int error = 0, int bytes = 0, int kind = 0) {
        ++last_close.close_count; last_close.close_session = g;
        last_close.close_reason = reason; last_close.close_errno = error;
        last_close.close_bytes = bytes; last_close.close_kind = kind;
        logger_log(logger, LOGGER_WARNING, "AirPlay event closed session=%u cause=%d errno=%d peek=%d kind=%d", g, reason, error, bytes, kind);
#ifdef __OHOS__
        OH_LOG_Print(LOG_APP, LOG_WARN, 0x0001, "HarmonyCast", "event channel closed session=%{public}u cause=%{public}d errno=%{public}d peek=%{public}d kind=%{public}d", g, reason, error, bytes, kind);
#endif
    }
    explicit Events(void *l) : logger(static_cast<logger_t *>(l)) {}
    ~Events() {
        stop.store(true);
        if (worker.joinable()) worker.join();
        if (listener >= 0) close(listener);
    }
    bool open() {
        if (listener >= 0) return true;
        listener = socket(AF_INET, SOCK_STREAM, 0);
        if (listener < 0) return false;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) || listen(listener, 2)) {
            close(listener); listener = -1; return false;
        }
        socklen_t length = sizeof(address);
        if (getsockname(listener, reinterpret_cast<sockaddr *>(&address), &length)) {
            close(listener); listener = -1; return false;
        }
        fcntl(listener, F_SETFL, O_NONBLOCK);
        port = ntohs(address.sin_port);
        worker = std::thread(&Events::loop, this);
        return true;
    }
    bool active(unsigned g) {
        if (stop.load()) return false;
        std::lock_guard<std::mutex> guard(lock);
        return owner && generation == g;
    }
    // Exactly one request may be outstanding. Replies are bounded and CSeq is
    // checked when present; an invalid channel cannot silently apply a later reply.
    int exchange(int fd, unsigned g, unsigned seq, const std::string &body, int &cause, int &error) {
        cause = HC_EVENT_CLOSE_REQUEST_IO; error = 0;
        const std::string packet = "POST /command RTSP/1.0\r\nCSeq: " + std::to_string(seq) +
            "\r\nContent-Type: application/x-apple-binary-plist\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\n\r\n" + body;
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        size_t sent = 0;
        while (sent < packet.size() && active(g) && Clock::now() < deadline) {
#ifdef MSG_NOSIGNAL
            ssize_t n = send(fd, packet.data() + sent, packet.size() - sent, MSG_NOSIGNAL);
#else
            ssize_t n = send(fd, packet.data() + sent, packet.size() - sent, 0);
#endif
            if (n > 0) { sent += static_cast<size_t>(n); continue; }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                pollfd p{fd, POLLOUT, 0}; poll(&p, 1, 100); continue;
            }
            error = n < 0 ? errno : 0; return -1;
        }
        if (sent != packet.size()) {
            cause = !active(g) ? HC_EVENT_CLOSE_OWNER : HC_EVENT_CLOSE_TIMEOUT;
            return -1;
        }
        std::string reply;
        while (active(g) && Clock::now() < deadline) {
            pollfd p{fd, POLLIN, 0};
            int ready = poll(&p, 1, 100);
            if (ready < 0 && errno == EINTR) continue;
            if (ready < 0) { error = errno; return -1; }
            if (!ready) continue;
            char buffer[4096];
            ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
            if (n <= 0) { cause = n == 0 ? HC_EVENT_CLOSE_EOF : HC_EVENT_CLOSE_SOCKET; error = n < 0 ? errno : 0; return -1; }
            reply.append(buffer, static_cast<size_t>(n));
            if (reply.size() > 65536) return -4;
            size_t end = reply.find("\r\n\r\n");
            if (end == std::string::npos) continue;
            if (end > 16384 || (reply.compare(0, 5, "RTSP/") && reply.compare(0, 5, "HTTP/"))) return -4;
            int code = 0;
            if (sscanf(reply.c_str(), "%*s %d", &code) != 1 || code < 100 || code > 599) return -4;
            size_t bytes = 0;
            bool have_length = false;
            size_t at = reply.find("\r\n") + 2;
            while (at < end) {
                size_t next = reply.find("\r\n", at);
                std::string line = reply.substr(at, next - at);
                std::transform(line.begin(), line.end(), line.begin(), [](unsigned char c) { return std::tolower(c); });
                if (line.compare(0, 15, "content-length:") == 0 || line.compare(0, 5, "cseq:") == 0) {
                    bool length = line.compare(0, 15, "content-length:") == 0;
                    const char *start = line.c_str() + (length ? 15 : 5);
                    while (*start == ' ' || *start == '\t') ++start;
                    if (!std::isdigit(static_cast<unsigned char>(*start))) return -4;
                    char *last = nullptr; errno = 0;
                    unsigned long value = strtoul(start, &last, 10);
                    while (last && (*last == ' ' || *last == '\t')) ++last;
                    if (errno || !last || *last) return -4;
                    if (length) {
                        if (value > 32768 || (have_length && bytes != value)) return -4;
                        bytes = value; have_length = true;
                    } else if (value != seq) return -4;
                }
                if (line.compare(0, 18, "transfer-encoding:") == 0) return -4;
                at = next + 2;
            }
            if (reply.size() < end + 4 + bytes) continue;
            if (reply.size() != end + 4 + bytes) return -4;
            if (code == 200 && bytes) {
                plist_t node = nullptr;
                plist_from_bin(reply.data() + end + 4, static_cast<uint32_t>(bytes), &node);
                if (!node || plist_get_node_type(node) != PLIST_DICT) { if (node) plist_free(node); return -4; }
                bool rejected = false;
                for (const char *key : {"status", "error"}) {
                    plist_t field = plist_dict_get_item(node, key);
                    if (field && plist_get_node_type(field) == PLIST_UINT) {
                        uint64_t value = 0; plist_get_uint_val(field, &value); rejected |= value != 0;
                    } else if (field && plist_get_node_type(field) == PLIST_STRING) rejected = true;
                }
                plist_free(node);
                if (rejected) return -6;
            }
            return code;
        }
        cause = !active(g) ? HC_EVENT_CLOSE_OWNER : HC_EVENT_CLOSE_TIMEOUT;
        return -1;
    }
    int request(int width, int height) {
        std::lock_guard<std::mutex> guard(lock);
        if (!owner || !state.ready || display_owner != owner || display.empty()) return -2;
        if (inflight || !pending.empty()) return -3;
        plist_t command = nullptr;
        plist_from_bin(display.data(), static_cast<uint32_t>(display.size()), &command);
        plist_t array = command && plist_get_node_type(command) == PLIST_DICT ? plist_dict_get_item(command, "displays") : nullptr;
        plist_t item = array && plist_get_node_type(array) == PLIST_ARRAY && plist_array_get_size(array) == 1 ? plist_array_get_item(array, 0) : nullptr;
        if (!item || plist_get_node_type(item) != PLIST_DICT) { if (command) plist_free(command); return -4; }
        plist_dict_set_item(item, "width", plist_new_uint(width));
        plist_dict_set_item(item, "height", plist_new_uint(height));
        plist_dict_set_item(item, "widthPixels", plist_new_uint(width));
        plist_dict_set_item(item, "heightPixels", plist_new_uint(height));
        plist_dict_set_item(item, "maxFPS", plist_new_uint(hc_display_fps(width, height, configured_fps)));
        plist_dict_set_item(item, "refreshRate", plist_new_real(1.0 / hc_display_fps(width, height, configured_refresh)));
        char *data = nullptr; uint32_t length = 0;
        plist_to_bin(command, &data, &length); plist_free(command);
        if (!data || !length) { free(data); return -4; }
        pending.assign(data, length); free(data);
        state.request_width = width; state.request_height = height;
        state.request_id = ++serial; state.status = 0;
        return 0;
    }
    void loop() {
        int client = -1;
        unsigned current = 0;
        while (!stop.load()) {
            unsigned g; void *o;
            { std::lock_guard<std::mutex> guard(lock); g = generation; o = owner; }
            if (g != current || !o) {
                if (client >= 0) {
                    std::lock_guard<std::mutex> guard(lock);
                    note_close(current, HC_EVENT_CLOSE_OWNER); close(client);
                }
                client = -1; current = g;
            }
            pollfd fds[2]{{listener, POLLIN, 0}, {client, POLLIN, 0}};
            int count = poll(fds, 2, 100);
            if (count < 0) continue;
            if (client >= 0 && fds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
                // A readable socket is not necessarily EOF. Observe only a bounded
                // prefix class; unknown data still fails closed, never gets swallowed.
                char prefix[16];
                ssize_t n = recv(client, prefix, sizeof(prefix), MSG_PEEK);
                int error = n < 0 ? errno : 0;
                if (n < 0 && (error == EAGAIN || error == EWOULDBLOCK || error == EINTR) &&
                    !(fds[1].revents & (POLLHUP | POLLERR | POLLNVAL))) continue;
                int kind = 0;
                if (n > 0) {
                    kind = 3; // other printable text
                    for (ssize_t i = 0; i < n; ++i) if (static_cast<unsigned char>(prefix[i]) < 9 || static_cast<unsigned char>(prefix[i]) > 126) kind = 4;
                    if (n >= 5 && !memcmp(prefix, "RTSP/", 5)) kind = 1;
                    if (n >= 5 && !memcmp(prefix, "HTTP/", 5)) kind = 2;
                }
                close(client); client = -1;
                std::lock_guard<std::mutex> guard(lock);
                note_close(current, n > 0 ? HC_EVENT_CLOSE_IDLE_INPUT : (n == 0 ? HC_EVENT_CLOSE_EOF : HC_EVENT_CLOSE_SOCKET), error, n > 0 ? static_cast<int>(n) : 0, kind);
                if (generation == current) {
                    state.ready = 0; state.status = -2;
                    if (!pending.empty()) state.completed_id = state.request_id;
                    pending.clear(); inflight = false;
                }
            }
            if (fds[0].revents & POLLIN) {
                sockaddr_in address{}; socklen_t length = sizeof(address);
                int fd = accept(listener, reinterpret_cast<sockaddr *>(&address), &length);
                if (fd >= 0) {
                    char ip[INET_ADDRSTRLEN]{}; inet_ntop(AF_INET, &address.sin_addr, ip, sizeof(ip));
                    std::lock_guard<std::mutex> guard(lock);
                    // A control session may change while poll() is waiting.
                    // Admit against fresh ownership, never its earlier snapshot.
                    if (generation != current) {
                        if (client >= 0) { note_close(current, HC_EVENT_CLOSE_OWNER); close(client); }
                        client = -1; current = generation;
                    }
                    if (!owner || peer != ip || client >= 0) close(fd);
                    else {
                        fcntl(fd, F_SETFL, O_NONBLOCK);
#ifdef SO_NOSIGPIPE
                        int one = 1; setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
                        client = fd; state.ready = 1;
                        logger_log(logger, LOGGER_INFO, "AirPlay event connected session=%u", current);
                    }
                }
            }
            std::string work; unsigned id = 0; int width = 0, height = 0;
            {
                std::lock_guard<std::mutex> guard(lock);
                if (client >= 0 && generation == current && owner && state.ready && !pending.empty()) {
                    work.swap(pending); inflight = true; id = state.request_id;
                    width = state.request_width; height = state.request_height;
                }
            }
            if (work.empty()) continue;
            int cause = 0, error = 0;
            int result = exchange(client, current, id, work, cause, error);
            {
                std::lock_guard<std::mutex> guard(lock);
                if (generation == current) {
                    inflight = false; state.completed_id = id; state.status = result;
                    if (result == 200) { state.ack_width = width; state.ack_height = height; }
                    if (result < 0) state.ready = 0;
                }
                if (result < 0) note_close(current, result == -4 ? HC_EVENT_CLOSE_INVALID_REPLY : (result == -6 ? HC_EVENT_CLOSE_REJECTED_REPLY : cause), error);
            }
            logger_log(logger, LOGGER_INFO, "AirPlay display reply session=%u request=%u status=%d size=%dx%d", current, id, result, width, height);
            if (result < 0) { close(client); client = -1; }
        }
        if (client >= 0) {
            std::lock_guard<std::mutex> guard(lock);
            note_close(current, HC_EVENT_CLOSE_SHUTDOWN); close(client);
        }
    }
};
std::mutex global_lock;
std::unique_ptr<Events> events;
}
extern "C" void airplay_events_set_display(void *owner, void *logger, const char *command, unsigned length,
                                           unsigned max_fps, unsigned refresh_rate) {
    if (!owner || !logger || !command || !length || length > 16384) return;
    std::lock_guard<std::mutex> guard(global_lock);
    if (!events) events.reset(new Events(logger));
    std::lock_guard<std::mutex> state(events->lock);
    if (events->owner && events->owner != owner) return;
    events->display_owner = owner; events->display.assign(command, length);
    events->configured_fps = max_fps; events->configured_refresh = refresh_rate;
}
extern "C" unsigned short airplay_events_offer(void *owner, const char *peer, void *logger) {
    in_addr address{};
    if (!owner || !logger || !peer || inet_pton(AF_INET, peer, &address) != 1) return 0;
    std::lock_guard<std::mutex> guard(global_lock);
    if (!events) events.reset(new Events(logger));
    {
        std::lock_guard<std::mutex> state(events->lock);
        if (events->owner != owner || events->peer != peer) {
            events->owner = owner; events->peer = peer; ++events->generation;
            events->pending.clear(); events->inflight = false;
            events->state = {}; events->state.session = events->generation;
            if (events->display_owner != owner) events->display.clear();
        }
    }
    if (events->open()) return events->port;
    std::lock_guard<std::mutex> state(events->lock);
    events->owner = nullptr; ++events->generation; events->state = {};
    return 0;
}
extern "C" int airplay_events_request(int width, int height) {
    if (width < 1 || height < 1 || width > 65535 || height > 65535) return -1;
    std::lock_guard<std::mutex> guard(global_lock);
    return events ? events->request(width, height) : -2;
}
extern "C" void airplay_events_get_status(airplay_event_status_t *out) {
    if (!out) return;
    *out = {};
    std::lock_guard<std::mutex> guard(global_lock);
    if (!events) return;
    std::lock_guard<std::mutex> state(events->lock);
    *out = events->state;
    out->close_count = events->last_close.close_count;
    out->close_session = events->last_close.close_session;
    out->close_reason = events->last_close.close_reason;
    out->close_errno = events->last_close.close_errno;
    out->close_bytes = events->last_close.close_bytes;
    out->close_kind = events->last_close.close_kind;
    out->ready = out->ready && events->owner && events->display_owner == events->owner && !events->display.empty();
    out->busy = events->inflight || !events->pending.empty();
}
extern "C" void airplay_events_owner_ended(void *owner) {
    std::lock_guard<std::mutex> guard(global_lock);
    if (!events) return;
    std::lock_guard<std::mutex> state(events->lock);
    if (events->display_owner == owner) { events->display.clear(); events->display_owner = nullptr; }
    if (events->owner == owner) {
        events->owner = nullptr; ++events->generation;
        events->pending.clear(); events->inflight = false; events->state = {};
    }
}
extern "C" void airplay_events_shutdown(void) {
    std::unique_ptr<Events> old;
    { std::lock_guard<std::mutex> guard(global_lock); old = std::move(events); }
}
