#include "direct_video.h"
#include "media_snapshot.h"
#include <arpa/inet.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <strings.h>
extern "C" {
#include "uxplay-lib/http_request.h"
#include <plist/plist.h>
}

namespace {
struct Play {
    std::string location;
    double fraction = 0, seconds = -1;
};

std::string_view trim(std::string_view value) {
    size_t first = value.find_first_not_of(" \t\r");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
}

bool equals_icase(std::string_view a, std::string_view b) {
    return a.size() == b.size() && !strncasecmp(a.data(), b.data(), a.size());
}

bool number(std::string_view value, double &out) {
    if (value.empty() || value.size() > 48 || value.find_first_not_of("0123456789.+-eE") != value.npos) return false;
    std::string text(value);
    char *end;
    out = strtod(text.c_str(), &end);
    return end == text.c_str() + text.size() && std::isfinite(out) && out >= 0;
}

bool read_text(std::string_view text, Play &play) {
    bool have_fraction = false, have_seconds = false;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        const auto line = trim(text.substr(0, newline));
        text = newline == text.npos ? std::string_view{} : text.substr(newline + 1);
        if (line.empty()) continue;
        const auto colon = line.find(':');
        if (colon == line.npos) return false;
        const auto key = trim(line.substr(0, colon)), value = trim(line.substr(colon + 1));
        if (equals_icase(key, "Content-Location")) {
            if (!play.location.empty() || value.empty()) return false;
            play.location = std::string(value);
        } else if (equals_icase(key, "Start-Position")) {
            if (have_fraction || !number(value, play.fraction) || play.fraction > 1) return false;
            have_fraction = true;
        } else if (equals_icase(key, "Start-Position-Seconds")) {
            if (have_seconds || !number(value, play.seconds)) return false;
            have_seconds = true;
        }
    }
    return !play.location.empty();
}

bool plist_position(plist_t dict, const char *key, double &value) {
    auto item = plist_dict_get_item(dict, key);
    if (!item) return true;
    if (PLIST_IS_REAL(item)) plist_get_real_val(item, &value);
    else if (PLIST_IS_INT(item) && !plist_int_val_is_negative(item)) {
        uint64_t whole = 0;
        plist_get_uint_val(item, &whole);
        value = static_cast<double>(whole);
    } else return false;
    return std::isfinite(value) && value >= 0;
}

bool read_plist(std::string_view data, Play &play) {
    plist_t root = nullptr;
    plist_from_bin(data.data(), static_cast<uint32_t>(data.size()), &root);
    auto item = PLIST_IS_DICT(root) ? plist_dict_get_item(root, "Content-Location") : nullptr;
    uint64_t length = 0;
    const char *url = PLIST_IS_STRING(item) ? plist_get_string_ptr(item, &length) : nullptr;
    bool ok = url && length && length <= 4096 &&
        plist_position(root, "Start-Position", play.fraction) && play.fraction <= 1 &&
        plist_position(root, "Start-Position-Seconds", play.seconds);
    if (ok) play.location.assign(url, length);
    plist_free(root);
    return ok;
}

// A numeric authority ties the initial fetch to the sender without DNS
// re-resolution. Accept IPv4-mapped TCP peers on dual-stack listeners.
bool sender_address(std::string_view host, bool ipv6, const unsigned char *peer, int len, bool &loopback) {
    unsigned char storage[16];
    if (!peer || (len != 4 && len != 16) ||
        inet_pton(ipv6 ? AF_INET6 : AF_INET, std::string(host).c_str(), storage) != 1) return false;
    static const unsigned char mapped[12] = {0,0,0,0,0,0,0,0,0,0,255,255};
    const unsigned char *ip = storage;
    int length = ipv6 ? 16 : 4;
    if (len == 16 && !memcmp(peer, mapped, sizeof(mapped))) { peer += 12; len = 4; }
    if (length == 16 && !memcmp(ip, mapped, sizeof(mapped))) { ip += 12; length = 4; }
    if (length != len || memcmp(ip, peer, len)) return false;
    static const unsigned char v6local[16] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
    loopback = len == 4 ? ip[0] == 127 : !memcmp(ip, v6local, 16);
    return true;
}

bool sender_movie(std::string_view url, const unsigned char *peer, int len) {
    if (url.size() > 4096) return false;
    for (unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7f || c == '\\' || c == '#') return false;
    }
    const auto scheme = url.find("://");
    if (scheme == url.npos) return false;
    const bool https = equals_icase(url.substr(0, scheme), "https");
    if (!https && !equals_icase(url.substr(0, scheme), "http")) return false;
    url.remove_prefix(scheme + 3);
    const auto slash = url.find('/');
    if (slash == url.npos || slash == 0) return false;
    const auto authority = url.substr(0, slash);
    const bool ipv6 = authority.front() == '[';
    auto end = ipv6 ? authority.find(']') : authority.find(':');
    if (ipv6 && end == authority.npos) return false;
    if (end == authority.npos) end = authority.size();
    const auto host = ipv6 ? authority.substr(1, end - 1) : authority.substr(0, end);
    bool loopback;
    if (!sender_address(host, ipv6, peer, len, loopback)) return false;
    const auto suffix = authority.substr(end + (ipv6 ? 1 : 0));
    const int default_port = https ? 443 : 80;
    int port = default_port;
    if (!suffix.empty()) {
        if (suffix.front() != ':' || suffix.size() < 2 || suffix.size() > 6) return false;
        port = 0;
        for (char c : suffix.substr(1)) {
            if (c < '0' || c > '9') return false;
            port = port * 10 + c - '0';
        }
    }
    if (port == 0 || port > 65535 || (port < 1024 && (loopback || port != default_port))) return false;
    const auto resource = url.substr(slash);
    const auto path = resource.substr(0, resource.find('?'));
    if (path.size() < 5) return false;
    const auto ext = path.substr(path.size() - 4);
    return equals_icase(ext, ".mp4") || equals_icase(ext, ".m4v") || equals_icase(ext, ".mov");
}

int play_request(http_request_t *request, const unsigned char *peer, int peer_len) {
    int size = 0;
    const char *body = http_request_get_data(request, &size);
    if (!body || size <= 0) return 400;
    if (size > 16384) return 413;
    std::string_view data(body, size);
    const char *header = http_request_get_header(request, "Content-Type");
    std::string_view mime = header ? header : "";
    mime = trim(mime.substr(0, mime.find(';')));
    bool binary = equals_icase(mime, "application/x-apple-binary-plist") ||
        (mime.empty() && data.substr(0, 8) == "bplist00");
    if (!binary && !mime.empty() && !equals_icase(mime, "text/parameters") && !equals_icase(mime, "text/plain")) return 415;
    Play play;
    if (!(binary ? read_plist(data, play) : read_text(data, play))) return 400;
    if (!sender_movie(play.location, peer, peer_len)) return 415;
    return media_play_video(std::move(play.location), play.fraction, play.seconds) ? 200 : 409;
}

int playback_info(char **body, int *size, const char **type) {
    const auto status = media_playback();
    plist_t dict = plist_new_dict();
    plist_dict_set_item(dict, "readyToPlay", plist_new_bool(status.ready));
    if (status.ready) {
        plist_dict_set_item(dict, "duration", plist_new_real(status.duration));
        plist_dict_set_item(dict, "position", plist_new_real(status.position));
        plist_dict_set_item(dict, "rate", plist_new_real(status.rate));
    }
    uint32_t length = 0;
    const auto result = plist_to_xml(dict, body, &length);
    plist_free(dict);
    if (result != PLIST_ERR_SUCCESS) return 500;
    *size = static_cast<int>(length);
    *type = "text/x-apple-plist+xml";
    return 200;
}
}

int direct_video_request(http_request_t *request, const unsigned char *peer, int peer_len,
                         char **body, int *body_len, const char **content_type) {
    *body = nullptr;
    *body_len = 0;
    *content_type = nullptr;
    std::string_view method = http_request_get_method(request), url = http_request_get_url(request);
    if (method == "GET" && url == "/playback-info") return playback_info(body, body_len, content_type);
    if (method == "GET" && url == "/scrub") {
        const auto status = media_playback();
        if (!status.id) return 409;
        char text[128];
        int n = snprintf(text, sizeof(text), "duration: %.9g\r\nposition: %.9g\r\n", status.duration, status.position);
        if (n < 0 || static_cast<size_t>(n) >= sizeof(text) || !(*body = strdup(text))) return 500;
        *body_len = n;
        *content_type = "text/parameters";
        return 200;
    }
    if (method != "POST") return 405;
    if (url == "/play") return play_request(request, peer, peer_len);
    if (url == "/stop") { direct_video_stop(); return 200; }
    const auto q = url.find('?');
    const auto path = url.substr(0, q);
    if (path != "/scrub" && path != "/rate") return 404;
    const std::string_view key = path == "/scrub" ? "position=" : "value=";
    if (q == url.npos || url.substr(q + 1, key.size()) != key) return 400;
    double value;
    if (!number(url.substr(q + 1 + key.size()), value)) return 400;
    if (path == "/scrub") return media_seek_video(value) ? 200 : 409;
    if (value != 0 && value != 1) return 400;
    return media_rate_video(value) ? 200 : 409;
}

void direct_video_stop() {
    media_stop_video();
}
