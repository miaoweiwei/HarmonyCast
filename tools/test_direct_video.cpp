// Normal AirPlay messages through the same HTTP parser, libplist and media
// snapshot as both receivers. No network or system media player is required.
#include "direct_media.h"
#include "direct_video.h"
#include "media_snapshot.h"
#include <arpa/inet.h>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <string>
extern "C" {
#include "http_request.h"
#include <plist/plist.h>
}

namespace {
struct Reply {
    int status;
    std::string type, body;
};

struct Client { const char *session, *ip; };

Reply send(const char *method, const char *path, const std::string &data = {},
           const char *type = "text/parameters", const char *ip = "192.168.6.101",
           Client *client = nullptr, const std::string &extra_headers = {}) {
    unsigned char peer[16];
    bool ipv6 = strchr(ip, ':') != nullptr;
    assert(inet_pton(ipv6 ? AF_INET6 : AF_INET, ip, peer) == 1);
    std::string header = std::string(method) + " " + path + " HTTP/1.1\r\nContent-Type: " + type +
        "\r\nContent-Length: " + std::to_string(data.size()) + "\r\n";
    if (client) header += std::string("X-Apple-Session-ID: ") + client->session + "\r\n";
    header += extra_headers + "\r\n";
    http_request_t *req = http_request_init();
    http_request_add_data(req, header.data(), header.size());
    if (!data.empty()) http_request_add_data(req, data.data(), data.size());
    assert(http_request_is_complete(req));
    char *body = nullptr;
    const char *response_type = nullptr;
    int size = 0;
    int status = client ? direct_media_request(client, peer, ipv6 ? 16 : 4, 0, nullptr, req,
                                               &body, &size, &response_type) :
                          direct_video_request(req, peer, ipv6 ? 16 : 4, &body, &size, &response_type);
    Reply result{status, response_type ? response_type : "", std::string(body ? body : "", size)};
    free(body);
    http_request_destroy(req);
    return result;
}

std::string play_plist(const char *url, const char *position, double value) {
    plist_t root = plist_new_dict();
    plist_dict_set_item(root, "Content-Location", plist_new_string(url));
    plist_dict_set_item(root, position, plist_new_real(value));
    char *bin = nullptr;
    uint32_t length = 0;
    assert(plist_to_bin(root, &bin, &length) == PLIST_ERR_SUCCESS);
    std::string bytes(bin, length);
    plist_mem_free(bin);
    plist_free(root);
    return bytes;
}

void check_video_handoff() {
    Client a{"album-A", "192.168.6.101"}, b{"album-B", "192.168.6.102"};
    auto play = [](Client &client) {
        std::string body = std::string("Content-Location: http://") + client.ip + "/clip.mp4";
        return send("POST", "/play", body, "text/parameters", client.ip, &client).status;
    };
    assert(play(a) == 200 && play(b) == 409);
    const auto first = media_playback().id;
    media_finish_video(first);
    assert(play(b) == 200); // A's control socket remains open.
    const auto second = media_playback().id;
    media_finish_video(first);
    assert(second != first && media_playback().id == second && play(a) == 409);

    // B preloads a still for its slideshow. Finishing the clip must retain it.
    const unsigned char png[] = {137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,
        8,4,0,0,0,181,28,12,2,0,0,0,11,73,68,65,84,120,218,99,100,248,15,0,1,5,1,1,39,24,227,102,
        0,0,0,0,73,69,78,68,174,66,96,130};
    std::string bytes(reinterpret_cast<const char *>(png), sizeof(png));
    std::string asset = "X-Apple-AssetKey: still\r\n";
    assert(send("PUT", "/photo", bytes, "image/png", b.ip, &b, asset + "X-Apple-AssetAction: cacheOnly\r\n").status == 200);
    media_finish_video(second);
    assert(play(a) == 409);
    assert(send("PUT", "/photo", {}, "image/png", b.ip, &b, asset + "X-Apple-AssetAction: displayCached\r\n").status == 200);
    assert(media_snapshot(0).photo && play(a) == 409);
    direct_media_reset();

    // A visible uncached photo also keeps its owner after replacing video.
    assert(play(a) == 200);
    const auto previous = media_playback().id;
    assert(send("PUT", "/photo", bytes, "image/png", a.ip, &a).status == 200);
    media_finish_video(previous);
    assert(media_snapshot(0).photo && play(b) == 409);
    direct_media_reset();
}

}

void test_direct_video() {
    const std::string movie = "http://192.168.6.101:52920/DCIM/clip.MOV?signature=abc%2Fxyz";
    Reply result = send("POST", "/play", "Content-Location: " + movie + "\r\nStart-Position: 0.25\r\n");
    assert(result.status == 200);
    auto state = media_snapshot(0);
    assert(state.video.url == movie && state.video.start_fraction == 0.25);
    const uint64_t id = state.video.id;
    assert(id && !media_playback().ready);

    result = send("GET", "/playback-info");
    plist_t waiting = nullptr;
    assert(plist_from_xml(result.body.data(), result.body.size(), &waiting) == PLIST_ERR_SUCCESS);
    uint8_t waiting_ready = 1;
    plist_get_bool_val(plist_dict_get_item(waiting, "readyToPlay"), &waiting_ready);
    assert(!waiting_ready && !plist_dict_get_item(waiting, "duration"));
    plist_free(waiting);
    media_report_video(id, 17.25, 120.5, 1, true);
    result = send("GET", "/scrub");
    assert(result.status == 200 && result.type == "text/parameters");
    assert(result.body.find("duration: 120.5") != std::string::npos);
    assert(result.body.find("position: 17.25") != std::string::npos);
    assert(send("POST", "/scrub?position=32.5").status == 200);
    assert(send("POST", "/rate?value=0").status == 200);
    state = media_snapshot(0);
    assert(state.video.seek_seconds == 32.5 && state.video.rate == 0);
    result = send("GET", "/playback-info");
    assert(result.status == 200 && result.type == "text/x-apple-plist+xml");
    plist_t plist = nullptr;
    assert(plist_from_xml(result.body.data(), result.body.size(), &plist) == PLIST_ERR_SUCCESS);
    double actual = 0;
    plist_get_real_val(plist_dict_get_item(plist, "position"), &actual);
    assert(actual == 17.25); // Reported by the player, while a seek is still pending.
    plist_get_real_val(plist_dict_get_item(plist, "rate"), &actual);
    assert(actual == 1);
    uint8_t ready = 0;
    plist_get_bool_val(plist_dict_get_item(plist, "readyToPlay"), &ready);
    assert(ready);
    plist_free(plist);
    assert(send("POST", "/rate?value=1").status == 200);
    assert(send("POST", "/rate?value=2").status == 400);

    const char *binary = "application/x-apple-binary-plist";
    const char *v6 = "fd02::123";
    const char *v6movie = "https://[fd02::123]/videos/test.mp4";
    assert(send("POST", "/play", play_plist(v6movie, "Start-Position-Seconds", 18.5), binary, v6).status == 200);
    state = media_snapshot(0);
    assert(state.video.url == v6movie && state.video.seek_revision && state.video.seek_seconds == 18.5);
    assert(send("POST", "/play", play_plist(v6movie, "Start-Position", 0.5), binary, v6).status == 200);
    state = media_snapshot(0);
    assert(state.video.start_fraction == 0.5);

    for (const char *unsupported : {"file:///data/local/clip.mp4", "http://other.local/video.mp4",
             "http://192.168.6.102:7777/video.mp4", "http://192.168.6.101:81/clip.mp4",
             "http://127.0.0.1:53123/video.mp4", "http://192.168.6.101/master.m3u8",
             "mlhls://localhost/master.m3u8"}) {
        assert(send("POST", "/play", std::string("Content-Location: ") + unsupported).status != 200);
        assert(media_snapshot(0).video.id == state.video.id);
    }
    assert(send("POST", "/stop").status == 200);
    assert(!media_snapshot(0).video.id && !media_playback().id);
    assert(send("POST", "/scrub?position=11").status == 409);
    media_clear();
    check_video_handoff();
}
