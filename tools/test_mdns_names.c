/* Keep this test at the wire boundary: the macOS sender resolves the
 * advertised service through the SRV target, even when the labels coincide. */
#include <assert.h>
#include <string.h>

#include "../entry/src/main/cpp/dnssd_ohos.c"

void cast_notify_log(int level, const char *message) {
    (void)level;
    (void)message;
}

int main(void) {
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
