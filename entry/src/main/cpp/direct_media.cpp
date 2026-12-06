// Direct AirPlay photo and video sessions share a presentation owner. HTTP
// connections may be short lived even while a named slideshow is still playing.
#include "direct_media.h"
#include "direct_video.h"
#include "media_snapshot.h"
#include "slideshow.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <strings.h>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <vector>

extern "C" {
#include "uxplay-lib/http_request.h"
}

namespace {
constexpr size_t max_slots = 16;
constexpr size_t max_cache_bytes = 24 * 1024 * 1024;
struct CachedPhoto {
    std::string key;
    std::shared_ptr<const MediaImage> image;
};
struct Session {
    std::string id;
    std::vector<unsigned char> peer, paired_key;
    unsigned zone = 0;
    bool showing_video = false;
    bool showing_slideshow = false;
    std::set<void *> connections;
    std::deque<CachedPhoto> cache;
    size_t bytes = 0;
};
std::mutex session_lock;
Session session;

struct ReverseChannel {
    std::string session_id;
    std::vector<unsigned char> peer, key;
    unsigned zone = 0;
    bool assets = false;
    std::string category, state;
    uint64_t generation = 0, number = 0, last_asset = 0;
};
std::map<void *, ReverseChannel> reverse_channels;
uint64_t next_number = 0, owner_generation = 0;

bool matches(const ReverseChannel &channel) {
    return channel.session_id == session.id && channel.zone == session.zone &&
           channel.peer == session.peer && channel.key == session.paired_key;
}

bool has_upgrade_token(const char *field) {
    if (!field) return false;
    while (*field) {
        while (*field == ' ' || *field == '\t' || *field == ',') ++field;
        const char *end = field;
        while (*end && *end != ',' && *end != ' ' && *end != '\t') ++end;
        if (end - field == 7 && !strncasecmp(field, "upgrade", 7)) return true;
        while (*end && *end != ',') ++end;
        field = end;
    }
    return false;
}

int open_reverse(void *conn, const unsigned char *peer, int len, unsigned zone,
                 const unsigned char *key, const char *id, http_request_t *request) {
    const char *upgrade = http_request_get_header(request, "Upgrade");
    const char *purpose = http_request_get_header(request, "X-Apple-Purpose");
    int body_length = 0;
    http_request_get_data(request, &body_length);
    if (!*id || body_length || !upgrade || strcasecmp(upgrade, "PTTH/1.0") ||
        !has_upgrade_token(http_request_get_header(request, "Connection"))) return 400;
    for (const unsigned char *c = reinterpret_cast<const unsigned char *>(id); *c; ++c)
        if (*c < 33 || *c > 126) return 400;
    bool assets = purpose && !strcasecmp(purpose, "slideshow");
    if (purpose && !assets && strcasecmp(purpose, "event")) return 501;
    ReverseChannel channel;
    channel.session_id = id;
    channel.peer.assign(peer, peer + len);
    channel.zone = zone;
    if (key) channel.key.assign(key, key + 32);
    channel.assets = assets;
    size_t same = 0;
    for (const auto &entry : reverse_channels) {
        const auto &other = entry.second;
        if (other.session_id == channel.session_id && other.zone == zone && other.peer == channel.peer &&
            other.key == channel.key && other.assets == assets) ++same;
    }
    if (same >= (assets ? 3u : 1u) || reverse_channels.size() >= 8) return 409;
    reverse_channels.emplace(conn, std::move(channel));
    return 101;
}

// The HTTP worker serializes events and accepts one reply per request. Player
// callbacks only update media state; they never write to the socket.
int event_packet(ReverseChannel &channel, char *out, size_t capacity) {
    std::string category, state;
    uint64_t generation = owner_generation, asset = 0;
    if (matches(channel)) {
        if (session.showing_slideshow) {
            const char *slide_state = nullptr;
            uint64_t revision = 0;
            if (slideshow_event(session.id.c_str(), &revision, &slide_state, &asset) &&
                std::strcmp(slide_state, "stopped")) {
                category = "slideshow";
                state = slide_state;
            }
        } else if (session.showing_video) {
            const auto playing = media_playback();
            if (playing.id) {
                generation = playing.id;
                category = "video";
                state = !playing.ready ? "loading" : playing.rate > 0 ? "playing" : "paused";
            }
        } else if (media_snapshot(0).photo) {
            category = "photo";
        }
    }
    if (!channel.category.empty() && (category != channel.category || generation != channel.generation)) {
        category = channel.category;
        state = "stopped";
        asset = channel.last_asset;
        channel.category.clear();
        channel.state.clear();
    } else {
        if (category.empty()) return 0;
        if (channel.category.empty()) channel.number = ++next_number;
        if (channel.category == category && channel.state == state && channel.last_asset == asset) return 0;
        channel.category = category;
        channel.state = state;
        channel.generation = generation;
        channel.last_asset = asset;
        // The ordinary photo protocol notifies the sender only when the session ends.
        if (category == "photo") return 0;
    }
    char last_asset[96] = {};
    if (category == "slideshow")
        std::snprintf(last_asset, sizeof(last_asset), "<key>lastAssetID</key><integer>%llu</integer>",
                      static_cast<unsigned long long>(asset));
    char body[512];
    int n = std::snprintf(body, sizeof(body),
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist version=\"1.0\"><dict>"
        "<key>category</key><string>%s</string><key>sessionID</key><integer>%llu</integer>"
        "<key>state</key><string>%s</string>%s</dict></plist>",
        category.c_str(), static_cast<unsigned long long>(channel.number), state.c_str(), last_asset);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(body)) return -1;
    int length = std::snprintf(out, capacity,
        "POST /event HTTP/1.1\r\nContent-Type: %s\r\nX-Apple-Session-ID: %s\r\nContent-Length: %d\r\n\r\n%s",
        category == "video" ? "application/x-apple-plist" : "text/x-apple-plist+xml",
        channel.session_id.c_str(), n, body);
    return length > 0 && static_cast<size_t>(length) < capacity ? length : -1;
}

void reset_locked() {
    session = {};
    slideshow_reset();
    media_set_photo(nullptr);
    direct_video_stop();
}

void cache_photo(const char *key, const std::shared_ptr<const MediaImage> &image) {
    auto &cache = session.cache;
    auto old = std::find_if(cache.begin(), cache.end(), [key](const CachedPhoto &p) { return p.key == key; });
    if (old != cache.end()) {
        session.bytes -= old->image->bytes.size();
        cache.erase(old);
    }
    while (cache.size() >= max_slots || session.bytes + image->bytes.size() > max_cache_bytes) {
        session.bytes -= cache.front().image->bytes.size();
        cache.pop_front();
    }
    cache.push_back({key, image});
    session.bytes += image->bytes.size();
}
}

extern "C" int direct_media_request(void *connection, const unsigned char *peer, int peer_len, unsigned zone,
                                    const unsigned char *paired_key, http_request_t *request,
                                    char **body, int *body_len, const char **content_type) {
    if (!connection || !peer || (peer_len != 4 && peer_len != 16)) return 400;
    const char *method = http_request_get_method(request);
    const char *path = http_request_get_url(request);
    if (!std::strcmp(method, "GET") && !std::strcmp(path, "/slideshow-features"))
        return slideshow_features(body, body_len, content_type);
    const char *id = http_request_get_header(request, "X-Apple-Session-ID");
    if (!id) id = "";
    if (std::strlen(id) > 128) return 400;
    bool photo = !std::strcmp(method, "PUT") && !std::strcmp(path, "/photo");
    bool play = !std::strcmp(method, "POST") && !std::strcmp(path, "/play");
    bool stop = !std::strcmp(method, "POST") && !std::strcmp(path, "/stop");
    bool slides = !std::strcmp(method, "PUT") && !std::strcmp(path, "/slideshows/1");
    unsigned duration = 0;
    if (slides) {
        if (!*id) return 400;
        int status = slideshow_settings(request, &duration);
        if (status != 200) return status;
    }
    const char *action = http_request_get_header(request, "X-Apple-AssetAction");
    const char *key = http_request_get_header(request, "X-Apple-AssetKey");
    bool preload = photo && action && !std::strcmp(action, "cacheOnly");
    bool cached = photo && action && !std::strcmp(action, "displayCached");
    if (photo && ((action && !cached && !preload) || (key && std::strlen(key) > 256) ||
                  ((cached || preload) && (!key || !*key)))) return 400;

    std::lock_guard<std::mutex> lock(session_lock);
    if (!std::strcmp(method, "POST") && !std::strcmp(path, "/reverse"))
        return open_reverse(connection, peer, peer_len, zone, paired_key, id, request);
    bool owned = !session.peer.empty();
    bool same = owned && session.zone == zone && session.peer.size() == static_cast<size_t>(peer_len) &&
                !std::memcmp(session.peer.data(), peer, peer_len) &&
                (paired_key ? session.paired_key.size() == 32 && !std::memcmp(session.paired_key.data(), paired_key, 32)
                            : session.paired_key.empty()) &&
                (*id ? session.id == id : session.id.empty() && session.connections.count(connection));
    bool start = play || (photo && !cached) || (slides && duration);
    if (owned && !same) {
        if (!start || slideshow_active()) return 409;
        // A player may finish while its sender keeps polling the same socket.
        // Keep ownership of an active movie, a displayed photo or a preload cache.
        // Named senders may close every control socket between requests while
        // continuing to receive playback events on their reverse connection.
        const bool connected = !session.connections.empty() ||
            std::any_of(reverse_channels.begin(), reverse_channels.end(),
                        [](const auto &entry) { return matches(entry.second); });
        if (connected &&
            ((!session.showing_video && !session.showing_slideshow) || !session.cache.empty() || media_playback().id)) return 409;
    }

    if (slides && !duration) {
        if (same && session.showing_slideshow) reset_locked();
        return slideshow_reply(body, body_len, content_type);
    }
    if (stop) {
        if (same) reset_locked();
        return 200;
    }
    if (cached && !owned) return 412;
    if (!owned && !start) return 409;

    std::shared_ptr<const MediaImage> image;
    if (slides) {
        int status = slideshow_reply(body, body_len, content_type);
        if (status != 200) return status;
        if (!same) reset_locked();
        direct_video_stop();
        slideshow_start(id, duration);
        session.showing_video = false;
        session.showing_slideshow = true;
    } else if (photo) {
        int size = 0;
        const char *data = http_request_get_data(request, &size);
        if (cached) {
            if (size) return 400;
            auto hit = std::find_if(session.cache.begin(), session.cache.end(),
                                    [key](const CachedPhoto &p) { return p.key == key; });
            if (hit == session.cache.end()) return 412;
            image = hit->image;
        } else {
            if (size > 8 * 1024 * 1024) return 413;
            image = media_image(data, size);
            if (!image) return 415;
        }
        if (owned && !same) reset_locked();
        if (preload) {
            cache_photo(key, image);
        } else {
            slideshow_reset();
            direct_video_stop();
            media_set_photo(image);
            session.showing_video = false;
            session.showing_slideshow = false;
        }
    } else {
        int status = direct_video_request(request, peer, peer_len, body, body_len, content_type);
        if (status != 200) return status;
        if (play) {
            if (!same) session = {};
            slideshow_reset();
            session.showing_video = true;
            session.showing_slideshow = false;
        }
    }
    if (!same) {
        ++owner_generation;
        session.id = id;
        session.zone = zone;
        session.peer.assign(peer, peer + peer_len);
        if (paired_key) session.paired_key.assign(paired_key, paired_key + 32);
    }
    session.connections.insert(connection);
    return 200;
}

extern "C" void direct_media_disconnected(void *connection) {
    std::lock_guard<std::mutex> lock(session_lock);
    reverse_channels.erase(connection);
    slideshow_reverse_disconnected(connection);
    if (session.connections.erase(connection) && session.connections.empty() && session.id.empty()) reset_locked();
}

extern "C" void direct_media_reset(void) {
    std::lock_guard<std::mutex> lock(session_lock);
    reset_locked();
}

extern "C" int direct_media_poll_reverse(void *connection, char *out, size_t capacity) {
    if (!connection) {
        slideshow_tick();
        return 0;
    }
    std::lock_guard<std::mutex> lock(session_lock);
    auto found = reverse_channels.find(connection);
    if (found == reverse_channels.end()) return -1;
    auto &channel = found->second;
    if (!channel.assets) return event_packet(channel, out, capacity);
    return matches(channel) && session.showing_slideshow
        ? slideshow_reverse_poll(connection, channel.session_id.c_str(), out, capacity) : 0;
}

extern "C" bool direct_media_reverse_reply(void *connection, int status, const void *body, size_t length) {
    std::lock_guard<std::mutex> lock(session_lock);
    auto found = reverse_channels.find(connection);
    if (found == reverse_channels.end()) return false;
    const auto &channel = found->second;
    if (!channel.assets) return status == 200 && length == 0;
    if (!matches(channel) || !session.showing_slideshow) return false;
    return slideshow_reverse_response(connection, channel.session_id.c_str(), status, body, length);
}
