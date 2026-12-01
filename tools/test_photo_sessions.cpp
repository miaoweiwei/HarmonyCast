#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "../entry/src/main/cpp/direct_media.h"
#include "../entry/src/main/cpp/media_snapshot.h"
#include "../entry/src/main/cpp/slideshow.h"

struct http_request_s {
    const char *method = "PUT", *url = "/photo", *session = "session-A";
    const char *action = nullptr, *asset = nullptr;
    std::vector<unsigned char> body;
};

extern "C" const char *http_request_get_method(http_request_t *r) { return r->method; }
extern "C" const char *http_request_get_url(http_request_t *r) { return r->url; }
extern "C" const char *http_request_get_header(http_request_t *r, const char *name) {
    if (!strcmp(name, "X-Apple-Session-ID")) return r->session;
    if (!strcmp(name, "X-Apple-AssetAction")) return r->action;
    if (!strcmp(name, "X-Apple-AssetKey")) return r->asset;
    return nullptr;
}
extern "C" const char *http_request_get_data(http_request_t *r, int *len) {
    *len = static_cast<int>(r->body.size());
    return reinterpret_cast<const char *>(r->body.data());
}
extern "C" int direct_video_request(http_request_t *, const unsigned char *, int, char **, int *, const char **) {
    return 501;
}
extern "C" void direct_video_stop() {}

int main() {
    int first, second;
    const unsigned char peer[4] = {127, 0, 0, 1}, other[4] = {127, 0, 0, 2};
    http_request_t r;
    auto send = [&](void *conn, const unsigned char *addr, const unsigned char *verified_key = nullptr) {
        char *body = nullptr;
        int len = 0;
        const char *type = nullptr;
        int status = direct_media_request(conn, addr, 4, 0, verified_key, &r, &body, &len, &type);
        free(body);
        return status;
    };
    // A real 1x1 PNG, including IHDR, IDAT and IEND.
    const std::vector<unsigned char> png = {137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,
        8,4,0,0,0,181,28,12,2,0,0,0,11,73,68,65,84,120,218,99,100,248,15,0,1,5,1,1,39,24,227,102,
        0,0,0,0,73,69,78,68,174,66,96,130};
    r.body = png;
    assert(send(&first, peer) == 200);
    const auto shown = media_snapshot(0).photo;
    assert(shown && shown->bytes == png);
    r.action = "cacheOnly"; r.asset = "A";
    assert(send(&first, peer) == 200);
    assert(media_snapshot(0).photo == shown);
    r.action = "displayCached"; r.body.clear();
    assert(send(&first, peer) == 200);
    assert(send(&second, other) == 409);
    direct_media_disconnected(&first);
    assert(send(&second, other) == 409);
    assert(send(&second, peer) == 200);
    r.asset = "absent";
    assert(send(&second, peer) == 412);
    r.method = "POST"; r.url = "/stop";
    assert(send(&first, other) == 409);
    assert(send(&second, peer) == 200);
    assert(!media_snapshot(0).photo);
    r.method = "PUT"; r.url = "/photo"; r.asset = "A";
    assert(send(&second, peer) == 412);
    r.action = nullptr; r.body = {1,2,3};
    assert(send(&second, peer) == 415);
    r.body = png; r.session = nullptr;
    assert(send(&first, peer) == 200);
    direct_media_disconnected(&first);
    r.body.clear(); r.action = "displayCached";
    assert(send(&second, peer) == 412);
    direct_media_reset();
    // The same logical session behind the same address still needs the verified
    // identity that created it, even if another paired sender is on that address.
    unsigned char key_a[32] = {1}, key_b[32] = {2};
    r.session = "paired"; r.action = "cacheOnly"; r.body = png;
    assert(send(&first, peer, key_a) == 200);
    direct_media_disconnected(&first);
    r.action = "displayCached"; r.body.clear();
    assert(send(&second, peer, key_b) == 409);
    assert(send(&second, peer, key_a) == 200);
    direct_media_reset();

    // The byte budget evicts before the slot limit. Insert a valid private PNG
    // chunk immediately before IEND; its payload is 6 MiB of zeros (CRC given below).
    std::vector<unsigned char> large(png.begin(), png.end() - 12);
    large.insert(large.end(), {0, 0x60, 0, 0, 'p', 'r', 'I', 'V'});
    large.resize(large.size() + 6 * 1024 * 1024, 0);
    large.insert(large.end(), {0xa4, 0x50, 0x2c, 0xc3});
    large.insert(large.end(), png.end() - 12, png.end());
    r.body = large; r.action = "cacheOnly";
    for (const char *name : {"A","B","C","D"}) {
        r.asset = name;
        assert(send(&first, peer) == 200);
    }
    r.action = "displayCached"; r.asset = "A"; r.body.clear();
    assert(send(&first, peer) == 412);
    r.asset = "B";
    assert(send(&first, peer) == 200 && media_snapshot(0).photo->bytes == large);
    direct_media_reset();

    // Small assets exercise the independent 16-entry limit.
    r.body = png; r.action = "cacheOnly";
    for (int i = 0; i < 17; ++i) {
        auto name = std::to_string(i);
        r.asset = name.c_str();
        assert(send(&first, peer) == 200);
    }
    r.body.clear(); r.asset = "0"; r.action = "displayCached";
    assert(send(&first, peer) == 412);
    r.asset = "1";
    assert(send(&first, peer) == 200);
    direct_media_reset();
    puts("PASS photo cache: session key binding, 16-entry limit and 24-MiB byte budget");
    puts("PASS photo receipt, cache display, peer ownership, reconnect, stop and cleanup");

    r.url = "/slideshows/1"; r.session = "slides"; r.action = r.asset = nullptr;
    const std::string playing = "<plist><dict><key>state</key><string>playing</string>"
        "<key>settings</key><dict><key>slideDuration</key><integer>1</integer>"
        "<key>theme</key><string>Classic</string></dict></dict></plist>";
    auto payload = [&](const std::string &xml) { r.body.assign(xml.begin(), xml.end()); };
    auto unsupported = playing;
    unsupported.replace(unsupported.find("Classic"), 7, "Reflections");
    payload(unsupported);
    assert(send(&first, peer, key_a) == 415 && !slideshow_active());
    payload(playing);
    assert(send(&first, peer, key_a) == 200 && slideshow_active());
    direct_media_disconnected(&first);
    assert(send(&second, peer, key_b) == 409);
    char message[512];
    assert(slideshow_reverse_poll(&first, "slides", message, sizeof(message)) > 0);
    assert(slideshow_reverse_poll(&second, "slides", message, sizeof(message)) == 0);
    // A new show on the same control session can use another channel while
    // the previous generation still has a response in flight.
    assert(send(&second, peer, key_a) == 200);
    assert(slideshow_reverse_poll(&second, "slides", message, sizeof(message)) > 0);
    assert(slideshow_reverse_response(&first, "slides", 204, nullptr, 0));
    assert(slideshow_active());
    assert(slideshow_reverse_response(&second, "slides", 204, nullptr, 0));
    assert(!slideshow_active());
    direct_media_reset();
    puts("PASS slideshow control ownership, Classic theme, one outstanding image and stale response across restart");
}
