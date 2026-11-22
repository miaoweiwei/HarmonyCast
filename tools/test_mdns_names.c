/* Keep this test at the wire boundary: the macOS sender resolves the
 * advertised service through the SRV target, even when the labels coincide. */
#include <assert.h>
#include <string.h>

#include "../entry/src/main/cpp/dnssd_ohos.c"

void cast_notify_log(int level, const char *message) {
    (void)level;
    (void)message;
}

static void read_pairing_id(ohos_dnssd_t *service, char out[37]) {
    assert(build_airplay_txt(service) == 0);
    for (int i = 0; i < service->airplay_txt_len;) {
        unsigned int length = service->airplay_txt[i++];
        assert(i + length <= service->airplay_txt_len);
        if (length == 39 && !memcmp(service->airplay_txt + i, "pi=", 3)) {
            memcpy(out, service->airplay_txt + i + 3, 36);
            out[36] = 0;
            return;
        }
        i += length;
    }
    assert(0 && "AirPlay pairing identifier missing");
}

static void test_pairing_ids(void) {
    char address[] = {2, 3, 4, 5, 6, 7};
    dnssd_t receiver = {.hw_addr = address, .hw_addr_len = 6};
    ohos_dnssd_t service = {.pub = &receiver};
    char first[37], second[37], repeated[37];
    char key1[] = "8899aabbccddeeff112233445566778800112233445566778899aabbccddeeff";
    char key2[] = "8899aabbccddeeff112233445566778800112233445566778899aabbccddeefe";
    dnssd_set_pk(&receiver, key1);
    read_pairing_id(&service, first);
    assert(first[8] == '-' && first[13] == '-' && first[18] == '-' && first[23] == '-');
    assert(first[14] == '8' && strchr("89ab", first[19]));
    dnssd_set_pk(&receiver, key2);
    read_pairing_id(&service, second);
    assert(strcmp(first, second) != 0 && "two receivers must not advertise the same pairing identity");
    dnssd_set_pk(&receiver, key1);
    read_pairing_id(&service, repeated);
    assert(!strcmp(first, repeated));
}

int main(void) {
    test_pairing_ids();
    const unsigned int flags = IFF_UP | IFF_MULTICAST;
    assert(iface_usable("wlan0", flags, inet_addr("192.0.2.57")));
    assert(!iface_usable("ancowlan0", flags, inet_addr("198.51.100.1")));
    dnssd_t public_service = {0};
    char station[] = "客厅.电视";
    public_service.name = station;
    ohos_dnssd_t service = {0};
    service.pub = &public_service;
    strcpy(service.hardware_id, "024643563501");
    service.raop_port = service.airplay_port = 7000;
    set_candidate_names(&service, 2);
    assert(strcmp(service.airplay_instance, "客厅.电视 (2)") == 0);
    assert(strcmp(service.host_name, "flowcast-024643563501.local") == 0);

    unsigned char packet[MDNS_PACKET_MAX] = {0};
    int len = build_probe(&service, packet);
    assert(len > 12);
    assert(packet[12] == strlen("客厅.电视 (2)"));
    assert(!conflicting_service(&service, packet, len));

    ohos_dnssd_t other = service;
    strcpy(other.hardware_id, "024643563502");
    set_candidate_names(&other, 2);
    assert(strcmp(service.host_name, other.host_name) != 0);
    assert(!conflicting_service(&other, packet, len));
    len = build_probe(&other, packet);
    assert(conflicting_service(&service, packet, len));
    assert(!conflicting_service(&service, packet, 13));

    /* An existing advertiser takes priority over our unannounced candidate. */
    len = build_announce(&other, packet, AF_INET, 1, 0, 0, 120, 0, 0);
    assert(conflicting_service(&service, packet, len));
    set_candidate_names(&service, 3);
    assert(!conflicting_service(&service, packet, len));

    public_service.name = "智慧屏智慧屏智慧屏智慧屏智慧屏智慧屏智慧屏智慧屏智慧屏智慧屏";
    set_candidate_names(&service, 12);
    assert(strlen(service.raop_instance) <= 63);
    assert(strstr(service.airplay_instance, " (12)") != NULL);
    assert(build_probe(&service, packet) > 12);

    service.n_ifaces = 2;
    service.ifaces[0].fd = 3;
    service.ifaces[1].fd = 4;
    service.ifaces[0].addr = inet_addr("192.0.2.57");
    service.ifaces[1].addr = inet_addr("198.51.100.1");
    service.ifaces[0].mask = service.ifaces[1].mask = inet_addr("255.255.255.0");
    assert(iface_index_for_peer(&service, 4, inet_addr("192.0.2.61")) == 0);
    assert(iface_index_for_peer(&service, 3, inet_addr("198.51.100.20")) == 1);
    return 0;
}
