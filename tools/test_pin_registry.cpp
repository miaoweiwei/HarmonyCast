#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sys/stat.h>
#include "../entry/src/main/cpp/cast_server.cpp"

extern "C" void cast_notify_pin(const char *) {}
extern "C" void cast_notify_log(int, const char *) {}
extern "C" void cast_notify_mirror_running(int) {}
extern "C" void audio_renderer_destroy() {}
extern "C" void raop_stop_httpd(raop_t *) { assert(false); }
extern "C" void raop_destroy(raop_t *) { assert(false); }
extern "C" void dnssd_unregister_raop(dnssd_t *) { assert(false); }
extern "C" void dnssd_unregister_airplay(dnssd_t *) { assert(false); }
extern "C" void dnssd_destroy(dnssd_t *) { assert(false); }

int main(int argc, char **argv) {
    assert(argc == 2);
    std::string keyfile = std::string(argv[1]) + "/receiver.pem";
    std::ofstream(keyfile) << "open identity";
    std::ofstream(keyfile + ".pin") << "paired identity";
    assert(cast_clear_paired_devices(keyfile.c_str())); // Never paired or started.
    g_state.paired_clients_path = keyfile + ".pin.clients";
    const char key[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa=";
    const char other[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb=";
    // An unpaired sender has no access even if its key has the correct shape.
    assert(!cb_check_register(nullptr, key));
    assert(cb_register_client(nullptr, key));
    assert(cb_register_client(nullptr, key));
    assert(cb_check_register(nullptr, key));
    assert(!cb_check_register(nullptr, other));
    assert(cb_register_client(nullptr, other));
    auto saved_path = g_state.paired_clients_path;
    g_state.paired_clients_path.clear();
    assert(!cb_check_register(nullptr, key));
    g_state.paired_clients_path = saved_path;
    assert(cb_check_register(nullptr, key));
    g_state.running = true;
    assert(cast_is_idle_for_restart());
    // A pair-verify handshake holds trust before it counts as a casting client.
    assert(cb_transport_connection(nullptr, true));
    assert(!cast_is_idle_for_restart() && !cast_stop_if_idle());
    assert(!cast_clear_paired_devices(keyfile.c_str()));
    assert(cb_check_register(nullptr, key));
    cb_transport_connection(nullptr, false);
    // Apple can close the first socket while a user is entering the displayed code.
    char test_pin[] = "0042";
    cb_display_pin(nullptr, test_pin);
    assert(!cast_is_idle_for_restart() && !cast_stop_if_idle());
    assert(!cast_clear_paired_devices(keyfile.c_str()));
    assert(cb_check_register(nullptr, key));
    g_state.pin_deadline = pin_monotonic_seconds();
    assert(cast_is_idle_for_restart());
    assert(cast_clear_paired_devices(keyfile.c_str()));
    assert(!cb_check_register(nullptr, key));
    assert(!cb_check_register(nullptr, other));
    std::string identity;
    std::getline(std::ifstream(keyfile), identity);
    assert(identity == "open identity");
    std::getline(std::ifstream(keyfile + ".pin"), identity);
    assert(identity == "paired identity");
    // An empty registry remains cleared after stop/restart; fresh PIN pairing can enrol again.
    g_state.paired_clients_path.clear();
    assert(cast_clear_paired_devices(keyfile.c_str()));
    g_state.paired_clients_path = saved_path;
    assert(!cb_check_register(nullptr, key));
    assert(cb_register_client(nullptr, key) && cb_check_register(nullptr, key));
    assert(!cast_clear_paired_devices(""));
    assert(!cast_clear_paired_devices((keyfile + "/unavailable/receiver.pem").c_str()));
    assert(!mkdir((keyfile + ".other.pin.clients").c_str(), 0700));
    assert(!cast_clear_paired_devices((keyfile + ".other").c_str()));
    char digits[5];
    cb_display_pin(nullptr, test_pin);
    assert(cast_copy_pairing_pin(digits) && !strcmp(digits, test_pin));
    g_state.pin_deadline = pin_monotonic_seconds();
    assert(!cast_copy_pairing_pin(digits) && !digits[0]);
    cb_display_pin(nullptr, test_pin);
    g_state.pin_deadline = pin_monotonic_seconds();
    assert(cast_stop_if_idle());
    assert(!cast_is_running() && !cast_is_idle_for_restart());
    assert(!cb_transport_connection(nullptr, true)); // A new socket racing teardown must be refused.
    cb_display_pin(nullptr, test_pin); // An in-flight callback arriving during unconditional stop.
    assert(cast_clear_paired_devices(keyfile.c_str()));
    assert(!cast_copy_pairing_pin(digits) && !digits[0]);
    puts("PASS PIN registry: persist, clear all, protect handshakes and identity, re-pair, UI expiry and stop");
}
