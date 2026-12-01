// Classic AirPlay fetches compressed photos on a sender-initiated reverse
// connection. A single preload provides the next cut without decoding on the
// protocol thread. Both device UIs render the ordinary photo snapshot.
#include "slideshow.h"
#include "media_snapshot.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

extern "C" {
#include "uxplay-lib/http_request.h"
#include <plist/plist.h>
}

namespace {
using Clock = std::chrono::steady_clock;
using Seconds = std::chrono::seconds;
constexpr size_t max_image_bytes = 8U * 1024 * 1024;
constexpr Seconds fetch_grace{12};

struct Slide {
    uint64_t id = 0;
    std::shared_ptr<const MediaImage> image;
};
struct Show {
    std::string session;
    unsigned duration = 0;
    uint64_t run = 0, revision = 0, last_asset = 0;
    bool displayed = false, exhausted = false;
    void *fetching = nullptr;
    Slide next;
    Clock::time_point due, deadline;
};
std::mutex guard;
Show show;
// A reply can arrive after Stop and a new Start on the very same socket.
// Preserve those tickets until the corresponding response or socket close.
std::map<void *, uint64_t> tickets;

struct Plist {
    plist_t value = nullptr;
    ~Plist() { plist_free(value); }
};

bool is_text(plist_t value, const char *expected) {
    uint64_t size = 0;
    const char *text = PLIST_IS_STRING(value) ? plist_get_string_ptr(value, &size) : nullptr;
    return text && size == std::strlen(expected) && !std::memcmp(text, expected, size);
}

bool read_uint(plist_t value, uint64_t &out) {
    if (!PLIST_IS_INT(value) || plist_int_val_is_negative(value)) return false;
    plist_get_uint_val(value, &out);
    return true;
}

int xml_reply(const char *xml, char **body, int *length, const char **type) {
    *body = strdup(xml);
    if (!*body) return 500;
    *length = static_cast<int>(std::strlen(xml));
    *type = "text/x-apple-plist+xml";
    return 200;
}

void stop_locked() {
    if (!show.duration) return;
    show.duration = 0;
    show.fetching = nullptr;
    show.next = {};
    media_set_photo(nullptr);
    ++show.revision;
}

void advance_locked(Clock::time_point now) {
    if (!show.duration) return;
    if (show.next.image && now >= show.due) {
        media_set_photo(std::move(show.next.image));
        show.last_asset = show.next.id;
        show.displayed = true;
        show.due = now + Seconds(show.duration);
        show.deadline = show.due + fetch_grace;
        ++show.revision;
    }
    if ((show.exhausted && now >= show.due) || now >= show.deadline) stop_locked();
}

Slide parse_asset(const void *data, size_t len) {
    Slide slide;
    if (!data || len < 8 || len > max_image_bytes + 16384 || std::memcmp(data, "bplist00", 8)) return {};
    Plist root;
    if (plist_from_bin(static_cast<const char *>(data), static_cast<uint32_t>(len), &root.value) != PLIST_ERR_SUCCESS ||
        !PLIST_IS_DICT(root.value)) return {};
    auto info = plist_dict_get_item(root.value, "info");
    if (!PLIST_IS_DICT(info) || !read_uint(plist_dict_get_item(info, "id"), slide.id)) return {};
    auto key = plist_dict_get_item(info, "key");
    uint64_t numeric;
    if (!is_text(key, "1") && !(read_uint(key, numeric) && numeric == 1)) return {};
    auto image = plist_dict_get_item(root.value, "data");
    uint64_t size = 0;
    const char *bytes = PLIST_IS_DATA(image) ? plist_get_data_ptr(image, &size) : nullptr;
    if (bytes && size <= max_image_bytes) slide.image = media_image(bytes, static_cast<size_t>(size));
    return slide;
}
}

int slideshow_features(char **body, int *length, const char **type) {
    return xml_reply("<?xml version=\"1.0\"?><plist version=\"1.0\"><dict><key>themes</key><array>"
        "<dict><key>key</key><string>Classic</string><key>name</key><string>Classic</string></dict>"
        "</array></dict></plist>", body, length, type);
}

int slideshow_reply(char **body, int *length, const char **type) {
    return xml_reply("<?xml version=\"1.0\"?><plist version=\"1.0\"><dict/></plist>", body, length, type);
}

int slideshow_settings(http_request_t *request, unsigned *duration) {
    int len = 0;
    const char *data = http_request_get_data(request, &len);
    if (!data || len <= 0) return 400;
    if (len > 16384) return 413;
    Plist root;
    const auto rc = len >= 8 && !std::memcmp(data, "bplist00", 8) ?
        plist_from_bin(data, len, &root.value) : plist_from_xml(data, len, &root.value);
    if (rc != PLIST_ERR_SUCCESS || !PLIST_IS_DICT(root.value)) return 400;
    auto state = plist_dict_get_item(root.value, "state");
    if (is_text(state, "stopped")) { *duration = 0; return 200; }
    if (!is_text(state, "playing")) return 400;
    auto settings = plist_dict_get_item(root.value, "settings");
    uint64_t seconds = 0;
    if (!PLIST_IS_DICT(settings) || !read_uint(plist_dict_get_item(settings, "slideDuration"), seconds) ||
        seconds < 1 || seconds > 3600) return 400;
    if (!is_text(plist_dict_get_item(settings, "theme"), "Classic")) return 415;
    *duration = static_cast<unsigned>(seconds);
    return 200;
}

void slideshow_start(const char *session_id, unsigned duration) {
    std::lock_guard<std::mutex> lock(guard);
    show.session = session_id;
    show.duration = duration;
    ++show.run;
    ++show.revision;
    show.displayed = show.exhausted = false;
    show.last_asset = 0;
    show.fetching = nullptr;
    show.next = {};
    show.due = Clock::now();
    show.deadline = show.due + fetch_grace;
    media_set_photo(nullptr);
}

void slideshow_reset() {
    std::lock_guard<std::mutex> lock(guard);
    stop_locked();
}

bool slideshow_active() {
    std::lock_guard<std::mutex> lock(guard);
    return show.duration != 0;
}

void slideshow_tick() {
    std::lock_guard<std::mutex> lock(guard);
    advance_locked(Clock::now());
}

bool slideshow_event(const char *session_id, uint64_t *generation, const char **state, uint64_t *last_asset) {
    std::lock_guard<std::mutex> lock(guard);
    if (!show.revision || !session_id || show.session != session_id) return false;
    *generation = show.revision;
    *state = !show.duration ? "stopped" : show.displayed ? "playing" : "loading";
    *last_asset = show.last_asset;
    return true;
}

int slideshow_reverse_poll(void *connection, const char *session_id, char *packet, size_t capacity) {
    std::lock_guard<std::mutex> lock(guard);
    if (!connection || !session_id || show.session != session_id || !show.duration || show.exhausted ||
        show.fetching || show.next.image || tickets.count(connection)) return 0;
    int size = std::snprintf(packet, capacity,
        "GET /slideshows/1/assets/1 HTTP/1.1\r\nContent-Length: 0\r\nAccept: application/x-apple-binary-plist\r\n"
        "X-Apple-Session-ID: %s\r\n\r\n", session_id);
    if (size < 0 || static_cast<size_t>(size) >= capacity) return 0;
    show.fetching = connection;
    tickets[connection] = show.run;
    return size;
}

bool slideshow_reverse_response(void *connection, const char *session_id, int status, const void *body, size_t len) {
    std::unique_lock<std::mutex> lock(guard);
    auto it = tickets.find(connection);
    if (it == tickets.end()) return false;
    const uint64_t requested_run = it->second;
    tickets.erase(it);
    if (!show.duration || show.run != requested_run || !session_id || show.session != session_id) return true;
    if (status == 204 || status == 404) {
        show.fetching = nullptr;
        show.exhausted = true;
        advance_locked(Clock::now());
        return true;
    }
    lock.unlock();
    Slide image = status == 200 ? parse_asset(body, len) : Slide{};
    lock.lock();
    if (!show.duration || show.run != requested_run || show.fetching != connection) return true;
    show.fetching = nullptr;
    if (!image.image) {
        stop_locked();
        return false;
    }
    show.next = std::move(image);
    advance_locked(Clock::now());
    return true;
}

void slideshow_reverse_disconnected(void *connection) {
    std::lock_guard<std::mutex> lock(guard);
    tickets.erase(connection);
    if (show.fetching == connection) show.fetching = nullptr;
}
