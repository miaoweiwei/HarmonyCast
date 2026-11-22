#include <cassert>
#include <cstdio>
#include <thread>
#include "../entry/src/main/cpp/cast_server.cpp"

extern "C" void cast_notify_log(int, const char *) {}
extern "C" void cast_notify_conn_count(int) {}

static const char *published_name = "Studio";
extern "C" const char *dnssd_get_name(dnssd_t *, int *) { return published_name; }
extern "C" int dnssd_get_discovery(dnssd_t *service, const char **name) {
    *name = service ? published_name : nullptr;
    return service ? DNSSD_ADVERTISED : DNSSD_UNKNOWN;
}

int main() {
    // A fresh discovery claim on another LAN must reach both UI bridges. A
    // snapshot already delivered to a caller remains valid after the rename.
    char before[64], after[64];
    g_state.dnssd = reinterpret_cast<dnssd_t *>(&published_name);
    cast_copy_service_name(before);
    assert(cast_get_discovery(after) == DNSSD_ADVERTISED && std::strcmp(before, after) == 0);
    published_name = "Studio (2)";
    cast_copy_service_name(after);
    assert(std::strcmp(before, "Studio") == 0 && std::strcmp(after, "Studio (2)") == 0);
    g_state.dnssd = nullptr;
    cast_copy_service_name(after);
    assert(after[0] == '\0');
    assert(cast_get_discovery(before) == DNSSD_UNKNOWN && before[0] == '\0');
    // Updating the target preserves a live receiver and its negotiated picture.
    g_state.running = true;
    g_state.open_connections = 2;
    g_state.http_port = 43997;
    g_state.width = 2560;
    g_state.height = 1440;
    unsigned short w = 0, h = 0;
    assert(cast_set_display_size(2560, 1440) == 0);
    cb_get_display_size(nullptr, &w, &h);
    assert(w == 2560 && h == 1440);
    for (int i = 0; i < 3; ++i) assert(cast_set_display_size(1920, 1080) == 0);
    int rw, rh, ow, oh;
    cast_get_display_sizes(&rw, &rh, &ow, &oh);
    assert(rw == 1920 && rh == 1080 && ow == 2560 && oh == 1440);
    assert(g_state.running && g_state.open_connections == 2 && g_state.http_port == 43997);
    assert(g_state.width == 2560 && g_state.height == 1440);
    cb_get_display_size(nullptr, &w, &h);
    assert(w == 1920 && h == 1080);
    for (auto invalid : {0, -1, 65536}) {
        assert(cast_set_display_size(invalid, 1080) == -1);
        assert(cast_set_display_size(1920, invalid) == -1);
    }
    cast_get_display_sizes(&rw, &rh, &ow, &oh);
    assert(rw == 1920 && rh == 1080 && ow == 1920 && oh == 1080);

    // UI writes and protocol replies must never mix width from one mode with
    // height from another. The offered pair may lag behind the requested pair.
    auto valid = [](int x, int y) {
        return (x == 1920 && y == 1080) || (x == 3840 && y == 2160);
    };
    std::thread writer([] {
        for (int i = 0; i < 20000; ++i)
            assert(cast_set_display_size(i % 2 ? 1920 : 3840, i % 2 ? 1080 : 2160) == 0);
    });
    std::thread reader([&] {
        for (int i = 0; i < 20000; ++i) {
            unsigned short x, y;
            cb_get_display_size(nullptr, &x, &y);
            assert(valid(x, y));
            int a, b, c, d;
            cast_get_display_sizes(&a, &b, &c, &d);
            assert(valid(a, b) && valid(c, d));
        }
    });
    writer.join(); reader.join();
    assert(cast_set_display_size(1280, 2832) == 0);
    cb_conn_destroy(nullptr);
    assert(g_state.width == 2560); // another protocol connection still exists
    cb_conn_destroy(nullptr);
    cast_get_display_sizes(&rw, &rh, &ow, &oh);
    assert(rw == 1280 && rh == 2832 && ow == 0 && oh == 0);
    assert(g_state.width == 0 && g_state.height == 0);
    puts("PASS display target: non-disruptive update, handshake snapshot, invalid input, concurrent pairs, disconnect reset");
}
