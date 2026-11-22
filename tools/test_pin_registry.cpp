#include <cassert>
#include <cstdio>
#include <cstring>
#include "../entry/src/main/cpp/cast_server.cpp"

extern "C" void cast_notify_pin(const char *) {}
extern "C" void cast_notify_log(int, const char *) {}

int main(int argc, char **argv) {
    assert(argc == 2);
    g_state.paired_clients_path = std::string(argv[1]) + "/pin.clients";
    const char key[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa=";
    // An unpaired sender has no access even if its key has the correct shape.
    assert(!cb_check_register(nullptr, key));
    assert(cb_register_client(nullptr, key));
    assert(cb_register_client(nullptr, key));
    assert(cb_check_register(nullptr, key));
    assert(!cb_check_register(nullptr, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb="));
    auto saved_path = g_state.paired_clients_path;
    g_state.paired_clients_path.clear();
    assert(!cb_check_register(nullptr, key));
    g_state.paired_clients_path = saved_path;
    assert(cb_check_register(nullptr, key));
    g_state.running = true;
    char digits[5];
    char test_pin[] = "0042";
    cb_display_pin(nullptr, test_pin);
    assert(cast_copy_pairing_pin(digits) && !strcmp(digits, test_pin));
    g_state.pin_deadline = pin_monotonic_seconds();
    assert(!cast_copy_pairing_pin(digits) && !digits[0]);
    cb_display_pin(nullptr, test_pin);
    g_state.running = false;
    assert(!cast_copy_pairing_pin(digits) && !digits[0]);
    puts("PASS PIN registry: unknown, duplicate, persisted, UI copy, expiry and stop");
}
