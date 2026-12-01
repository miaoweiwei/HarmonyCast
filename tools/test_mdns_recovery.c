/* Run the public DNS-SD API and its responder thread against a simulated LAN.
 * No socket or interface operation in the backend reaches the host network. */
#include <arpa/inet.h>
#include <arpa/nameser.h>
#include <assert.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static atomic_uint wifi_address, ethernet_address;
static atomic_int enumerate_reversed, enumeration_error;
static atomic_uint wifi_index = 2;
static atomic_int scans;
static atomic_int reject_join;
static atomic_int reject_announcement, failed_announcements;
static atomic_int rejected_joins;
static atomic_int successful_joins;
static atomic_int live_memberships;
static atomic_uint advertised_address, advertised_ethernet;
static atomic_int has_conflicting_owner, advertised_number;
enum { WITHDRAWN_RAOP = 1, WITHDRAWN_AIRPLAY = 2 };
static atomic_int withdrawn_services;
static int reply_fd = -1;
static unsigned char reply[1500];
static size_t reply_length;
static atomic_int next_fd = 32;
static atomic_uint joined_address[1024];

static int simulated_interfaces(struct ifaddrs **list) {
    atomic_fetch_add(&scans, 1);
    *list = NULL;
    if (atomic_load(&enumeration_error)) {
        errno = EAGAIN;
        return -1;
    }
    const char *names[] = {"wlan0", "eth0"};
    uint32_t addresses[] = {atomic_load(&wifi_address), atomic_load(&ethernet_address)};
    if (!addresses[0] && !addresses[1]) return 0;
    struct wifi_entry {
        struct ifaddrs interface;
        struct sockaddr_in address, mask;
    } *entries = calloc(2, sizeof(*entries));
    assert(entries);
    int count = 0;
    int reversed = atomic_load(&enumerate_reversed);
    for (int i = 0; i < 2; ++i) {
        int index = reversed ? 1 - i : i;
        if (!addresses[index]) continue;
        struct wifi_entry *entry = &entries[count];
        entry->address.sin_family = entry->mask.sin_family = AF_INET;
        entry->address.sin_addr.s_addr = addresses[index];
        entry->mask.sin_addr.s_addr = inet_addr("255.255.255.0");
        entry->interface.ifa_name = (char *)names[index];
        entry->interface.ifa_flags = IFF_UP | IFF_RUNNING | IFF_MULTICAST;
        entry->interface.ifa_addr = (struct sockaddr *)&entry->address;
        entry->interface.ifa_netmask = (struct sockaddr *)&entry->mask;
        if (count > 0) entries[count - 1].interface.ifa_next = &entry->interface;
        ++count;
    }
    *list = &entries[0].interface;
    return 0;
}

static int simulated_socket(int family, int type, int protocol) {
    (void)type;
    (void)protocol;
    if (family != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    int fd = atomic_fetch_add(&next_fd, 1);
    assert(fd < (int)(sizeof(joined_address) / sizeof(joined_address[0])));
    return fd;
}

static int simulated_close(int fd) {
    assert(fd >= 32 && fd < atomic_load(&next_fd));
    if (atomic_exchange(&joined_address[fd], 0)) atomic_fetch_sub(&live_memberships, 1);
    return 0;
}

static int simulated_setsockopt(int fd, int level, int option, const void *value, socklen_t length) {
    if (level == IPPROTO_IP && option == IP_ADD_MEMBERSHIP) {
        assert(length >= sizeof(struct ip_mreq));
        uint32_t address = ((const struct ip_mreq *)value)->imr_interface.s_addr;
        if (atomic_load(&reject_join) ||
            (address != atomic_load(&wifi_address) && address != atomic_load(&ethernet_address))) {
            atomic_fetch_add(&rejected_joins, 1);
            errno = EADDRNOTAVAIL;
            return -1;
        }
        assert(address && !atomic_exchange(&joined_address[fd], address));
        atomic_fetch_add(&live_memberships, 1);
        atomic_fetch_add(&successful_joins, 1);
    }
    return 0;
}

/* ns_parserr presents labels with escaped punctuation and octets. Compare the
 * uncompressed DNS names so the expectation can use the literal receiver name. */
static int dns_name_matches(const char *presentation, const char *expected) {
    unsigned char actual[NS_MAXCDNAME] = {0}, wanted[NS_MAXCDNAME] = {0};
    assert(ns_name_pton(presentation, actual, sizeof(actual)) >= 0);
    assert(ns_name_pton(expected, wanted, sizeof(wanted)) >= 0);
    return memcmp(actual, wanted, sizeof(actual)) == 0;
}

static ssize_t observe_packet(int fd, const void *buffer, size_t length, int flags,
                              const struct sockaddr *to, socklen_t to_length) {
    (void)flags;
    (void)to_length;
    assert(to->sa_family == AF_INET);
    ns_msg message;
    assert(ns_initparse(buffer, (int)length, &message) == 0);
    if (atomic_load(&has_conflicting_owner) && !ns_msg_getflag(message, ns_f_qr) &&
        ns_msg_count(message, ns_s_ns) > 0) {
        ns_rr proposed;
        assert(ns_parserr(&message, ns_s_ns, 0, &proposed) == 0);
        if (ns_rr_type(proposed) == ns_t_srv &&
            !strcmp(ns_rr_name(proposed), "Receiver._airplay._tcp.local")) {
            /* An existing owner replies with the same name but a different SRV
             * port. Reuse the question's name compression and move the single
             * proposed SRV from the authority to the answer section. */
            assert(length <= sizeof(reply) && ns_rr_rdlen(proposed) >= 7);
            memcpy(reply, buffer, length);
            reply[2] = 0x84;
            reply[7] = 1;
            reply[9] = 0;
            reply[ns_rr_rdata(proposed) - (const unsigned char *)buffer + 5] ^= 1;
            reply_fd = fd;
            reply_length = length;
        }
    }
    uint32_t address = 0;
    int airplay = 0, raop = 0;
    for (int i = 0; i < ns_msg_count(message, ns_s_an); ++i) {
        ns_rr record;
        assert(ns_parserr(&message, ns_s_an, i, &record) == 0);
        if (!ns_rr_ttl(record)) {
            if (ns_rr_type(record) == ns_t_ptr) {
                char target[NS_MAXDNAME];
                assert(ns_name_uncompress(ns_msg_base(message), ns_msg_end(message),
                                          ns_rr_rdata(record), target, sizeof(target)) > 0);
                if (dns_name_matches(ns_rr_name(record), "_raop._tcp.local") &&
                    dns_name_matches(target, "020406080A0C@Receiver (2)._raop._tcp.local"))
                    atomic_fetch_or(&withdrawn_services, WITHDRAWN_RAOP);
                if (dns_name_matches(ns_rr_name(record), "_airplay._tcp.local") &&
                    dns_name_matches(target, "Receiver (2)._airplay._tcp.local"))
                    atomic_fetch_or(&withdrawn_services, WITHDRAWN_AIRPLAY);
            }
            continue;
        }
        if (ns_rr_type(record) == ns_t_a) {
            assert(ns_rr_rdlen(record) == sizeof(address));
            memcpy(&address, ns_rr_rdata(record), sizeof(address));
            assert(address == atomic_load(&joined_address[fd]));
        }
        if (ns_rr_type(record) == ns_t_srv) {
            const unsigned char *data = ns_rr_rdata(record);
            assert(ns_rr_rdlen(record) >= 7 && ((data[4] << 8) | data[5]) == 7000);
            if (dns_name_matches(ns_rr_name(record), "Receiver._airplay._tcp.local")) airplay = 1;
            if (dns_name_matches(ns_rr_name(record), "Receiver (2)._airplay._tcp.local")) airplay = 2;
            if (dns_name_matches(ns_rr_name(record), "020406080A0C@Receiver._raop._tcp.local")) raop = 1;
            if (dns_name_matches(ns_rr_name(record), "020406080A0C@Receiver (2)._raop._tcp.local")) raop = 2;
        }
    }
    if (address && airplay && raop) {
        if (atomic_load(&reject_announcement)) {
            atomic_fetch_add(&failed_announcements, 1);
            errno = ENETUNREACH;
            return -1;
        }
        assert(airplay == raop);
        atomic_store(&advertised_number, airplay);
        if (address == atomic_load(&ethernet_address)) atomic_store(&advertised_ethernet, address);
        else atomic_store(&advertised_address, address);
    }
    return (ssize_t)length;
}

/* Advance only the responder's timers: the test deadline uses real time. */
static long long scaled_microseconds(void) {
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return (value.tv_sec * 1000000LL + value.tv_nsec / 1000) * 40;
}

static int simulated_gettimeofday(struct timeval *value, void *zone) {
    (void)zone;
    long long us = scaled_microseconds();
    value->tv_sec = us / 1000000;
    value->tv_usec = us % 1000000;
    return 0;
}

static int simulated_poll(struct pollfd *fds, nfds_t count, int timeout_ms) {
    for (nfds_t i = 0; i < count; ++i) {
        fds[i].revents = fds[i].fd == reply_fd ? POLLIN : 0;
        if (fds[i].revents) return 1;
    }
    assert(timeout_ms >= 0);
    usleep((useconds_t)timeout_ms * 25);
    return 0;
}

static ssize_t read_probe_reply(int fd, void *buffer, size_t length, int flags) {
    (void)flags;
    assert(fd == reply_fd && length >= reply_length);
    reply_fd = -1;
    memcpy(buffer, reply, reply_length);
    return (ssize_t)reply_length;
}

#define recv read_probe_reply
#define getifaddrs simulated_interfaces
#define freeifaddrs free
#define if_nametoindex(name) (!strcmp((name), "wlan0") ? atomic_load(&wifi_index) : 3U)
#define socket simulated_socket
#define close simulated_close
#define setsockopt simulated_setsockopt
#define bind(fd, address, length) 0
#define connect(fd, address, length) (errno = ENETUNREACH, -1)
#define sendto observe_packet
#define poll simulated_poll
#define gettimeofday simulated_gettimeofday
#include "../entry/src/main/cpp/dnssd_ohos.c"

void cast_notify_log(int level, const char *message) {
    (void)level;
    (void)message;
}

/* Checks are bounded even if the worker exits or never notices the interface. */
#define WAIT_FOR(condition) do { \
    for (int tries = 0; !(condition) && tries < 500; ++tries) usleep(4000); \
    assert(condition); \
} while (0)

int main(void) {
    const char hardware[] = {2, 4, 6, 8, 10, 12};
    const uint32_t old_ip = inet_addr("192.0.2.10"), new_ip = inet_addr("198.51.100.7");
    int error = 0;
    dnssd_t *receiver = dnssd_init("Receiver", 8, hardware, sizeof(hardware), 0, &error);
    assert(receiver && !error);
    assert(dnssd_register_raop(receiver, 7000) == 0); /* started while Wi-Fi is off */
    assert(dnssd_register_airplay(receiver, 7000) == 0);
    const char *name = NULL;
    assert(dnssd_get_discovery(receiver, &name) == DNSSD_OFFLINE && !name);

    atomic_store(&reject_announcement, 1);
    atomic_store(&wifi_address, old_ip);
    WAIT_FOR(atomic_load(&failed_announcements) > 0);
    assert(dnssd_get_discovery(receiver, &name) == DNSSD_PUBLISHING && !name);
    atomic_store(&reject_announcement, 0);
    WAIT_FOR(atomic_load(&advertised_address) == old_ip);
    assert(dnssd_get_discovery(receiver, &name) == DNSSD_ADVERTISED && strcmp(name, "Receiver") == 0);
    int joins = atomic_load(&successful_joins);
    int first_scan = atomic_load(&scans);
    WAIT_FOR(atomic_load(&scans) >= first_scan + 3);
    assert(atomic_load(&successful_joins) == joins);

    atomic_store(&enumeration_error, 1);
    first_scan = atomic_load(&scans);
    WAIT_FOR(atomic_load(&scans) >= first_scan + 3);
    assert(atomic_load(&live_memberships) == 1 && atomic_load(&successful_joins) == joins);
    atomic_store(&enumeration_error, 0);
    atomic_store(&wifi_address, new_ip);
    WAIT_FOR(atomic_load(&advertised_address) == new_ip);
    assert(atomic_load(&live_memberships) == 1);

    atomic_store(&wifi_address, 0);
    WAIT_FOR(atomic_load(&live_memberships) == 0);
    assert(dnssd_get_discovery(receiver, &name) == DNSSD_OFFLINE && !name);
    atomic_store(&advertised_address, 0);
    atomic_store(&reject_join, 1);
    atomic_store(&wifi_address, new_ip);
    WAIT_FOR(atomic_load(&rejected_joins) > 0);
    WAIT_FOR(dnssd_get_discovery(receiver, &name) == DNSSD_PUBLISHING && !name);
    assert(!atomic_load(&advertised_address));
    atomic_store(&reject_join, 0); /* same address; must retry failed membership */
    WAIT_FOR(atomic_load(&advertised_address) == new_ip);

    uint32_t ethernet = inet_addr("203.0.113.9");
    atomic_store(&ethernet_address, ethernet);
    WAIT_FOR(atomic_load(&advertised_ethernet) == ethernet);
    assert(atomic_load(&live_memberships) == 2);
    joins = atomic_load(&successful_joins);
    atomic_store(&enumerate_reversed, 1);
    first_scan = atomic_load(&scans);
    WAIT_FOR(atomic_load(&scans) >= first_scan + 3);
    assert(atomic_load(&successful_joins) == joins && atomic_load(&live_memberships) == 2);

    /* The next Wi-Fi has another receiver using the base label. Both DNS-SD
     * services and the name returned to callers must agree on the new suffix. */
    atomic_store(&has_conflicting_owner, 1);
    atomic_store(&wifi_index, 7); /* recreated wlan0, same name and IPv4 address */
    WAIT_FOR(atomic_load(&advertised_number) == 2);
    assert(atomic_load(&successful_joins) == joins + 1);
    assert(strcmp(dnssd_get_name(receiver, NULL), "Receiver (2)") == 0);
    assert(dnssd_get_discovery(receiver, &name) == DNSSD_ADVERTISED && strcmp(name, "Receiver (2)") == 0);

    atomic_store(&withdrawn_services, 0);
    dnssd_unregister_raop(receiver);
    assert(atomic_load(&withdrawn_services) == WITHDRAWN_RAOP);
    dnssd_unregister_airplay(receiver);
    assert(atomic_load(&withdrawn_services) == (WITHDRAWN_RAOP | WITHDRAWN_AIRPLAY));
    assert(dnssd_get_discovery(receiver, &name) != DNSSD_ADVERTISED && !name);
    dnssd_destroy(receiver);
    assert(atomic_load(&live_memberships) == 0);
    puts("PASS offline start, IPv4 reannouncement, transient scan failure, join retry, dual interfaces, collision renaming and service withdrawal");
    return 0;
}
