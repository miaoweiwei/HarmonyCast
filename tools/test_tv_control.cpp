// Exercise the Vision 5 control wire and the real sender registry without radio or media hardware.
#include <cassert>
#include <sys/time.h>
#include <thread>
#include "../entry/src/main/cpp/cast_server.cpp"
#define main vision5_main
#include "../compat/vision5/receiver.cpp"
#undef main

extern "C" int dnssd_get_discovery(dnssd_t *, const char **name) {
    *name = nullptr;
    return 0;
}
static unsigned fixture_session = 0xfedcba98U;
extern "C" void airplay_events_get_status(airplay_event_status_t *status) { status->session = fixture_session; }
extern "C" int airplay_events_request(int, int) { assert(false); return -1; }
extern "C" void audio_renderer_set_enabled(int) { assert(false); }
extern "C" void audio_renderer_destroy(void) {}
extern "C" void raop_stop_httpd(raop_t *) { assert(false); }
extern "C" void raop_destroy(raop_t *) { assert(false); }
extern "C" void dnssd_unregister_raop(dnssd_t *) { assert(false); }
extern "C" void dnssd_unregister_airplay(dnssd_t *) { assert(false); }
extern "C" void dnssd_destroy(dnssd_t *) { assert(false); }

static void expect_reply(int client, int command, int request_id, int packet_type, int result,
                         unsigned extra = 0) {
    const uint32_t request[] = {htonl(command), htonl(request_id), 0};
    assert(send(client, request, sizeof(request), 0) == sizeof(request));
    uint32_t header[5];
    assert(recv(client, header, sizeof(header), MSG_WAITALL) == sizeof(header));
    assert(header[0] == htonl(packet_type) && header[1] == htonl(request_id));
    assert(header[2] == htonl(result) && header[3] == 0 && header[4] == htonl(extra));
}

static void expect_idle_snapshot(int client, bool idle) {
    // The fixture has no advertised service and no authenticated senders.
    expect_reply(client, 4, 0, -1, idle, fixture_session);
    uint32_t stats[12];
    assert(recv(client, stats, sizeof(stats), MSG_WAITALL) == sizeof(stats));
    assert(stats[8] == 0);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    const std::string keyfile = std::string(argv[1]) + "/tv-receiver.pem";
    const char sender[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa=";
    g_state.paired_clients_path = keyfile + ".pin.clients";
    assert(cb_register_client(nullptr, sender));
    g_state.running = true;

    int sockets[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    const int client = sockets[0];
    bridge_socket = sockets[1];
    const timeval deadline = {3, 0};
    for (int socket : sockets) {
        assert(setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &deadline, sizeof(deadline)) == 0);
    }
    ready = true;
    std::thread controls([&] { handle_controls(keyfile.c_str()); });

    assert(cb_transport_connection(nullptr, true));
    expect_idle_snapshot(client, false);
    expect_reply(client, 5, 12, -6, 0);
    assert(cb_check_register(nullptr, sender));
    expect_reply(client, 6, 13, -7, 0);
    assert(cast_is_running());
    cb_transport_connection(nullptr, false);
    char challenge[] = "0238";
    cb_display_pin(nullptr, challenge);
    expect_reply(client, 6, 14, -7, 0);
    {
        std::lock_guard<std::mutex> lock(g_state.lock);
        g_state.pin_deadline = pin_monotonic_seconds();
    }
    expect_idle_snapshot(client, true);
    expect_reply(client, 5, 15, -6, 1);
    assert(!cb_check_register(nullptr, sender));
    assert(access((keyfile + ".pin.clients").c_str(), F_OK) == -1 && errno == ENOENT);
    expect_reply(client, 5, 16, -6, 1);
    expect_reply(client, 6, 17, -7, 1);
    assert(!cast_is_running());
    expect_reply(client, 6, 18, -7, 0); // The control loop lives until Java closes the bridge.
    assert(shutdown(client, SHUT_RDWR) == 0);
    controls.join();
    close(client);
    close(bridge_socket);
    puts("PASS TV control: idle stats, busy and successful replies, persistent clear, bridge close");
}
