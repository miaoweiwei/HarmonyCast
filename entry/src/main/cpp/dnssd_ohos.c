/*
 * dnssd_ohos.c - DNS-SD backend for HarmonyOS.
 *
 * Drop-in replacement for lib/dns_sd/dns_sd.c (Bonjour) and lib/mdnsd/dnssd_mdnsd.c
 * (built-in responder): same dnssd.h contract, same TXT record contents and order,
 * but the mDNS packets are sent and received by our own UDP socket instead of a
 * daemon. Needed because OHOS ships no dns_sd.h, no Avahi and no mDNSResponder.
 *
 * One worker thread owns the IPv4/IPv6 sockets: it answers PTR/SRV/TXT/A queries
 * for our two services (_airplay._tcp and _raop._tcp) and re-announces them every
 * ~2 minutes. Nothing here blocks the caller.
 *
 * GPLv3: derived from UxPlay (https://github.com/FDH2/UxPlay). The TXT record
 * builders follow lib/dns_sd/dns_sd.c byte for byte; the responder follows
 * lib/mdnsd/mdnsd.c.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <ifaddrs.h>
#include <net/if.h>
#ifdef __linux__
#include <linux/rtnetlink.h>
#endif

#include "uxplay-lib/dnssd_identity.h"
#include "dnssd.h"
#include "dnssdint.h"
#include "global.h"
#include "logger.h"
#include "cast_bridge.h"
#include "utils.h"

#define MDNS_PORT        5353
#define MDNS_GROUP4      "224.0.0.251"
#define MDNS_GROUP6      "ff02::fb"
#define MDNS_TXT_MAX     1024
#define MDNS_NAME_MAX    256
#define MDNS_PACKET_MAX  1500
#define MDNS_TTL_SERVICE 4500
#define MDNS_ANNOUNCE_MS (120 * 1000)
#define MDNS_MAX_IFACES  8
#define MDNS_REFRESH_MS  2000
#define MDNS_NAME_CHOICES 32

#define T_A    1
#define T_PTR  12
#define T_TXT  16
#define T_SRV  33
#define T_ANY  255
#define C_IN   1
#define C_ANY  255

typedef struct {
    char name[IFNAMSIZ];
    unsigned index;
    int expired;
    int advertised;
    uint32_t addr;
    uint32_t mask;
    int fd;
} mdns_iface4;

typedef struct ohos_dnssd_s {
    dnssd_t *pub;

    unsigned char raop_txt[MDNS_TXT_MAX];
    int raop_txt_len;
    unsigned char airplay_txt[MDNS_TXT_MAX];
    int airplay_txt_len;

    unsigned short raop_port;
    unsigned short airplay_port;
    int raop_registered;
    int airplay_registered;

    char hardware_id[2 * MAX_HWADDR_LEN + 1];
    char host_name[MDNS_NAME_MAX];
    char raop_instance[MDNS_NAME_MAX];
    char airplay_instance[MDNS_NAME_MAX];
    char raop_fqdn[MDNS_NAME_MAX];
    char airplay_fqdn[MDNS_NAME_MAX];

    /* One mDNS socket per usable IPv4 interface. A phone that is both a hotspot
     * on one subnet and a Wi-Fi client on another must answer on both, otherwise
     * the AirPlay sender on the hotspot subnet never discovers us. */
    mdns_iface4 ifaces[MDNS_MAX_IFACES];
    unsigned name_number;
    /* dnssd_get_name returns borrowed strings to RTSP request threads. Once
     * published a slot stays immutable until the receiver is destroyed. */
    char published_names[MDNS_NAME_CHOICES][64];
    int n_ifaces;
    int lan_present;
    int sock6;
    int running;
    int stop_requested;
    pthread_t thread;
    pthread_mutex_t lock;
} ohos_dnssd_t;

/* Forward declarations: interface helpers live further down, after send_packet(). */
static int iface_usable(const char *name, unsigned int flags, uint32_t addr);
static int open_socket4(uint32_t iface_addr);
static int open_socket6(void);
static int enumerate_ifaces4(mdns_iface4 *ifaces);
static int refresh_interfaces(ohos_dnssd_t *d);
static int iface_index_for_peer(const ohos_dnssd_t *d, int fd, uint32_t peer);
static int send_packet(int fd, int family, const unsigned char *pkt, int len);
static void send_packet_to(int fd, int family, const unsigned char *pkt, int len,
                           const struct sockaddr *to, socklen_t tolen);
static uint32_t detect_local_ipv4(void);
static int write_name_c(unsigned char *p, int cap, const char *name, int comp_off);


/* ------------------------------------------------------------ TXT items */

static int txt_add(unsigned char *buf, int *len, const char *key, const char *value) {
    int klen = (int) strlen(key);
    int vlen = (int) strlen(value);
    int item = klen + 1 + vlen;
    if (item > 255 || *len + item + 1 > MDNS_TXT_MAX) {
        return -1;
    }
    buf[(*len)++] = (unsigned char) item;
    memcpy(buf + *len, key, (size_t) klen);
    *len += klen;
    buf[(*len)++] = 0x3d;
    memcpy(buf + *len, value, (size_t) vlen);
    *len += vlen;
    return 0;
}

static void set_candidate_names(ohos_dnssd_t *d, unsigned number) {
    d->name_number = number;
    const char *name = d->pub->name;
    char suffix[16] = "";
    if (number > 1) {
        snprintf(suffix, sizeof(suffix), " (%u)", number);
    }

    /* RAOP adds the device ID to the service label. Keep both labels within the
     * DNS limit, and move the cut back to a UTF-8 character boundary. */
    size_t available = 63 - strlen(d->hardware_id) - 1 - strlen(suffix);
    size_t bytes = strlen(name);
    if (bytes > available) {
        bytes = available;
        while (bytes > 0 && ((unsigned char) name[bytes] & 0xc0) == 0x80) {
            bytes--;
        }
    }
    snprintf(d->airplay_instance, sizeof(d->airplay_instance), "%.*s%s", (int) bytes, name, suffix);
    snprintf(d->raop_instance, sizeof(d->raop_instance), "%s@%s", d->hardware_id, d->airplay_instance);
    snprintf(d->airplay_fqdn, sizeof(d->airplay_fqdn), "%s._airplay._tcp.local", d->airplay_instance);
    snprintf(d->raop_fqdn, sizeof(d->raop_fqdn), "%s._raop._tcp.local", d->raop_instance);

    /* A hostname label uses letters, digits and hyphens. The app's persistent
     * AirPlay device ID distinguishes hosts even while Bonjour caches remain. */
    char label[32];
    size_t used = 0;
    for (size_t i = 0; i < bytes && used < sizeof(label) - 1; i++) {
        unsigned char c = (unsigned char) name[i];
        if (c < 128 && isalnum(c)) {
            label[used++] = (char) tolower(c);
        } else if (used > 0 && label[used - 1] != '-') {
            label[used++] = '-';
        }
    }
    if (used > 0 && label[used - 1] == '-') {
        used--;
    }
    label[used] = '\0';
    snprintf(d->host_name, sizeof(d->host_name), "%s-%s.local",
             used ? label : "flowcast", d->hardware_id);
}

/* ------------------------------------------------------- packet writers */

static int write_u16(unsigned char *p, int v) {
    p[0] = (unsigned char) ((v >> 8) & 0xff);
    p[1] = (unsigned char) (v & 0xff);
    return 2;
}

static int write_u32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char) ((v >> 24) & 0xff);
    p[1] = (unsigned char) ((v >> 16) & 0xff);
    p[2] = (unsigned char) ((v >> 8) & 0xff);
    p[3] = (unsigned char) (v & 0xff);
    return 4;
}

/* "a.b.local" -> length prefixed labels + root label. Bytes written, or -1. */
static int write_name(unsigned char *p, int cap, const char *name) {
    return write_name_c(p, cap, name, -1);
}

/* "a.b.local" -> labels; when comp_off is a valid 14-bit offset the last label
 * ("local") is emitted as a compression pointer to it, mirroring what mDNSResponder
 * and Avahi send. Bytes written, or -1. */
static int write_name_c(unsigned char *p, int cap, const char *name, int comp_off) {
    int out = 0;
    const char *s = name;
    int last_dot = -1;
    if (comp_off >= 0) {
        const char *d = strrchr(name, '.');
        if (d) {
            last_dot = (int) (d - name);
        }
    }
    while (*s) {
        const char *dot = strchr(s, '.');
        if (s == name) {
            /* The service instance is a single label, including any dots. */
            const char *suffixes[] = {"._airplay._tcp.local", "._raop._tcp.local"};
            size_t total = strlen(name);
            for (size_t i = 0; i < sizeof(suffixes) / sizeof(*suffixes); i++) {
                size_t suffix_len = strlen(suffixes[i]);
                if (total > suffix_len && strcmp(name + total - suffix_len, suffixes[i]) == 0) {
                    dot = name + total - suffix_len;
                    break;
                }
            }
        }
        if (last_dot >= 0 && (int) (s - name) == last_dot) {
            if (out + 2 > cap) {
                return -1;
            }
            p[out++] = (unsigned char) (0xc0 | ((comp_off >> 8) & 0x3f));
            p[out++] = (unsigned char) (comp_off & 0xff);
            return out;
        }
        int len = dot ? (int) (dot - s) : (int) strlen(s);
        if (len <= 0 || len > 63 || out + len + 1 > cap) {
            return -1;
        }
        p[out++] = (unsigned char) len;
        memcpy(p + out, s, (size_t) len);
        out += len;
        if (!dot) {
            break;
        }
        s = dot + 1;
    }
    if (out + 1 > cap) {
        return -1;
    }
    p[out++] = 0;
    return out;
}

/* Read a name (supports compression pointers) from a received packet. */
static int read_name(const unsigned char *pkt, int len, int off, char *out, int out_cap) {
    int out_len = 0;
    int jumps = 0;
    int next_off = -1;
    out[0] = 0;
    while (off >= 0 && off < len) {
        unsigned char c = pkt[off];
        if ((c & 0xc0) == 0xc0) {
            if (off + 1 >= len || jumps++ > 8) {
                return -1;
            }
            int ptr = ((c & 0x3f) << 8) | pkt[off + 1];
            if (next_off < 0) {
                next_off = off + 2;
            }
            off = ptr;
            continue;
        }
        if (c == 0) {
            off++;
            break;
        }
        if (c > 63 || off + 1 + c > len || out_len + c + 2 >= out_cap) {
            return -1;
        }
        if (out_len > 0) {
            out[out_len++] = '.';
        }
        memcpy(out + out_len, pkt + off + 1, c);
        out_len += c;
        off += 1 + c;
    }
    out[out_len] = 0;
    return next_off >= 0 ? next_off : off;
}

/* Resource record: name + type + class + ttl + rdlength, then the rdata my caller
 * writes at pkt + off + returned_header_size. Returns header size, or -1. */
static int write_rr_header(unsigned char *pkt, int off, const char *name, int type,
                           int rclass, uint32_t ttl, int rdlen, int comp_off) {
    int n = write_name_c(pkt + off, MDNS_PACKET_MAX - off, name, comp_off);
    if (n < 0 || off + n + 10 + rdlen > MDNS_PACKET_MAX) {
        return -1;
    }
    int out = n;
    out += write_u16(pkt + off + out, type);
    out += write_u16(pkt + off + out, rclass);
    out += write_u32(pkt + off + out, ttl);
    out += write_u16(pkt + off + out, rdlen);
    return out;
}

/* PTR rdata = instance FQDN as an uncompressed name. Returns bytes written. */
static int add_ptr(unsigned char *pkt, int off, const char *service_fqdn,
                   const char *instance_fqdn, uint32_t ttl, int comp_off) {
    unsigned char rdata[MDNS_NAME_MAX + 8];
    int rdlen = write_name_c(rdata, MDNS_NAME_MAX, instance_fqdn, comp_off);
    if (rdlen < 0) {
        return -1;
    }
    int hdr = write_rr_header(pkt, off, service_fqdn, T_PTR, C_IN, ttl, rdlen, comp_off);
    if (hdr < 0) {
        return -1;
    }
    memcpy(pkt + off + hdr, rdata, (size_t) rdlen);
    return hdr + rdlen;
}

/* SRV rdata = priority(2) weight(2) port(2) target-name. */
static int add_srv(unsigned char *pkt, int off, const char *instance_fqdn,
                   const char *host, unsigned short port, uint32_t ttl, int cache_flush,
                   int comp_off) {
    unsigned char rdata[MDNS_NAME_MAX + 8];
    int target = write_name_c(rdata + 6, MDNS_NAME_MAX, host, comp_off);
    if (target < 0) {
        return -1;
    }
    write_u16(rdata, 0);
    write_u16(rdata + 2, 0);
    write_u16(rdata + 4, (int) port);
    int rdlen = 6 + target;
    int hdr = write_rr_header(pkt, off, instance_fqdn, T_SRV,
                              C_IN | (cache_flush ? 0x8000 : 0), ttl, rdlen, comp_off);
    if (hdr < 0) {
        return -1;
    }
    memcpy(pkt + off + hdr, rdata, (size_t) rdlen);
    return hdr + rdlen;
}

/* TXT rdata = the length-prefixed items we built for the service. */
static int add_txt(unsigned char *pkt, int off, const char *instance_fqdn,
                   const unsigned char *txt, int txt_len, uint32_t ttl, int cache_flush,
                   int comp_off) {
    int rdlen = txt_len > 0 ? txt_len : 1;
    int hdr = write_rr_header(pkt, off, instance_fqdn, T_TXT,
                              C_IN | (cache_flush ? 0x8000 : 0), ttl, rdlen, comp_off);
    if (hdr < 0) {
        return -1;
    }
    if (txt_len > 0) {
        memcpy(pkt + off + hdr, txt, (size_t) txt_len);
    } else {
        pkt[off + hdr] = 0;
    }
    return hdr + rdlen;
}

/* A rdata = 4 bytes IPv4. */
static int add_a(unsigned char *pkt, int off, const char *host, uint32_t addr_be,
                 uint32_t ttl, int cache_flush, int comp_off) {
    int hdr = write_rr_header(pkt, off, host, T_A, C_IN | (cache_flush ? 0x8000 : 0), ttl, 4,
                              comp_off);
    if (hdr < 0) {
        return -1;
    }
    memcpy(pkt + off + hdr, &addr_be, 4);
    return hdr + 4;
}

/* AAAA rdata = 16 bytes IPv6. */
static int add_aaaa(unsigned char *pkt, int off, const char *host,
                    const unsigned char addr[16], uint32_t ttl, int cache_flush,
                    int comp_off) {
    int hdr = write_rr_header(pkt, off, host, 28, C_IN | (cache_flush ? 0x8000 : 0), ttl, 16,
                              comp_off);
    if (hdr < 0) {
        return -1;
    }
    memcpy(pkt + off + hdr, addr, 16);
    return hdr + 16;
}

/* ------------------------------------------------------------- sockets */

/* Pick a non-loopback IPv4 address via an unconnected UDP socket. */
static uint32_t detect_local_ipv4(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return 0;
    }
    struct sockaddr_in remote;
    memset(&remote, 0, sizeof(remote));
    remote.sin_family = AF_INET;
    remote.sin_port = htons(53);
    remote.sin_addr.s_addr = inet_addr("223.5.5.5");
    uint32_t addr = 0;
    if (connect(fd, (struct sockaddr *) &remote, sizeof(remote)) == 0) {
        struct sockaddr_in local;
        socklen_t len = sizeof(local);
        if (getsockname(fd, (struct sockaddr *) &local, &len) == 0) {
            addr = local.sin_addr.s_addr;
        }
    }
    close(fd);
    return addr;
}


/* Monotonic milliseconds: clock_gettime() is not exposed by the OHOS musl headers. */
static long long now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long) tv.tv_sec * 1000LL + (long long) (tv.tv_usec / 1000);
}

/* ------------------------------------------------------------ responder */

/* Build one response packet carrying both services and the host address. */
static int build_announce(ohos_dnssd_t *d, unsigned char *pkt, int family,
                           int include_airplay, int include_raop, int include_host,
                           uint32_t ttl, int goodbye, uint32_t addr4) {
    memset(pkt, 0, 12);
    write_u16(pkt + 2, 0x8400);   /* QR + AA */
    int off = 12;
    int count = 0;
    int comp = -1;   /* later records point at the first instance name for compression */

    if (include_raop) {
        int n = add_ptr(pkt, off, "_raop._tcp.local", d->raop_fqdn, goodbye ? 0 : ttl, comp);
        if (n > 0) { off += n; count++; }
        n = add_srv(pkt, off, d->raop_fqdn, d->host_name, d->raop_port,
                    goodbye ? 0 : ttl, 1, comp);
        if (n > 0) { off += n; count++; }
        n = add_txt(pkt, off, d->raop_fqdn, d->raop_txt, d->raop_txt_len,
                    goodbye ? 0 : ttl, 1, comp);
        if (n > 0) { off += n; count++; }
    }
    if (include_airplay) {
        int n = add_ptr(pkt, off, "_airplay._tcp.local", d->airplay_fqdn, goodbye ? 0 : ttl, comp);
        if (n > 0) { off += n; count++; }
        n = add_srv(pkt, off, d->airplay_fqdn, d->host_name, d->airplay_port,
                    goodbye ? 0 : ttl, 1, comp);
        if (n > 0) { off += n; count++; }
        n = add_txt(pkt, off, d->airplay_fqdn, d->airplay_txt, d->airplay_txt_len,
                    goodbye ? 0 : ttl, 1, comp);
        if (n > 0) { off += n; count++; }
    }
    if (include_host) {
        if (family == AF_INET) {
            if (addr4) {
                int n = add_a(pkt, off, d->host_name, addr4, goodbye ? 0 : ttl, 1, comp);
                if (n > 0) { off += n; count++; }
            }
        } else {
            unsigned char any6[16];
            memset(any6, 0, sizeof(any6));
            (void) any6;
        }
    }
    write_u16(pkt + 6, count);   /* ancount */
    return off;
}

/* These sends are nonblocking. Keep the descriptors and their records under
 * the same lock so withdrawal, refresh and publication cannot use a recycled fd. */
enum { RECORD_RAOP = 1, RECORD_AIRPLAY = 2, RECORD_HOST = 4 };

static unsigned active_records(const ohos_dnssd_t *d) {
    unsigned services = (d->raop_registered ? RECORD_RAOP : 0) |
                        (d->airplay_registered ? RECORD_AIRPLAY : 0);
    return services ? services | RECORD_HOST : 0;
}

static int announce_on(ohos_dnssd_t *d, int fd, int family, uint32_t address,
                        uint32_t ttl, unsigned records) {
    if (fd < 0 || !records) return 0;
    unsigned char packet[MDNS_PACKET_MAX];
    int len = build_announce(d, packet, family, records & RECORD_AIRPLAY, records & RECORD_RAOP,
                             records & RECORD_HOST, ttl, ttl == 0, address);
    int sent = send_packet(fd, family, packet, len);
    /* Each service requires a PTR, SRV and TXT; a usable IPv4 endpoint also
     * requires its host A record. Do not report a partial packet as ready. */
    int expected = 3 * !!(records & RECORD_AIRPLAY) + 3 * !!(records & RECORD_RAOP) +
                   (family == AF_INET && address && (records & RECORD_HOST));
    return sent && packet[7] == expected;
}

static void announce_all_locked(ohos_dnssd_t *d, uint32_t ttl, unsigned records) {
    for (int i = 0; i < d->n_ifaces; i++) {
        mdns_iface4 *link = &d->ifaces[i];
        int sent = announce_on(d, link->fd, AF_INET, link->addr, ttl, records);
        if (records & RECORD_AIRPLAY) link->advertised = ttl > 0 && sent;
    }
    announce_on(d, d->sock6, AF_INET6, 0, ttl, records);
}

static void announce_all(ohos_dnssd_t *d, uint32_t ttl) {
    pthread_mutex_lock(&d->lock);
    announce_all_locked(d, ttl, active_records(d));
    pthread_mutex_unlock(&d->lock);
}

/* Answer a query: decide which of our records the question names.
 *
 * Two conventions matter for compatibility:
 *  - legacy unicast queries (source port != 5353) get the answer unicast to that
 *    source, with TTL 0 and the query ID echoed, exactly like mDNSResponder;
 *  - the QU bit (top bit of qclass) asks for a unicast reply even on port 5353.
 * Every other query is answered by multicast on the interface it arrived on. */
/* _services._dns-sd._udp.local PTR answer: the list of service types we expose.
 * Senders (pyatv, some Windows/Android AirPlay clients) enumerate this before
 * browsing, so an unanswered enumeration looks like "no receiver here". */
static int build_services_answer(unsigned char *pkt, int include_airplay, int include_raop) {
    memset(pkt, 0, 12);
    write_u16(pkt + 2, 0x8400);   /* QR + AA */
    int off = 12;
    int count = 0;
    if (include_raop) {
        int n = add_ptr(pkt, off, "_services._dns-sd._udp.local", "_raop._tcp.local",
                        MDNS_TTL_SERVICE, -1);
        if (n > 0) { off += n; count++; }
    }
    if (include_airplay) {
        int n = add_ptr(pkt, off, "_services._dns-sd._udp.local", "_airplay._tcp.local",
                        MDNS_TTL_SERVICE, -1);
        if (n > 0) { off += n; count++; }
    }
    write_u16(pkt + 6, count);
    return off;
}

static void handle_query(ohos_dnssd_t *d, const unsigned char *pkt, int len, int family,
                         int fd, const struct sockaddr *src, socklen_t srclen) {
    uint32_t addr4 = 0;
    if (family == AF_INET) {
        pthread_mutex_lock(&d->lock);
        uint32_t peer = (src && srclen >= sizeof(struct sockaddr_in) && src->sa_family == AF_INET)
            ? ((const struct sockaddr_in *) src)->sin_addr.s_addr : 0;
        int idx = iface_index_for_peer(d, fd, peer);
        if (idx >= 0) {
            addr4 = d->ifaces[idx].addr;
            fd = d->ifaces[idx].fd;
        }
        pthread_mutex_unlock(&d->lock);
    }
    if (len < 12) {
        return;
    }
    int flags = (pkt[2] << 8) | pkt[3];
    if (flags & 0x8000) {
        return;   /* a response, not a question */
    }
    int legacy_unicast = 0;
    if (srclen > 0 && src != NULL) {
        if (family == AF_INET && src->sa_family == AF_INET) {
            const struct sockaddr_in *s4 = (const struct sockaddr_in *) src;
            if (ntohs(s4->sin_port) != MDNS_PORT) {
                legacy_unicast = 1;
            }
        } else if (family == AF_INET6 && src->sa_family == AF_INET6) {
            const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *) src;
            if (ntohs(s6->sin6_port) != MDNS_PORT) {
                legacy_unicast = 1;
            }
        }
    }
    int qdcount = (pkt[4] << 8) | pkt[5];
    int off = 12;
    int want_ap = 0;
    int want_raop = 0;
    int want_host = 0;
    int want_services = 0;   /* _services._dns-sd._udp.local: list our service types */
    for (int i = 0; i < qdcount && off > 0 && off < len; i++) {
        char name[MDNS_NAME_MAX];
        int next = read_name(pkt, len, off, name, sizeof(name));
        if (next < 0 || next + 4 > len) {
            break;
        }
        int qtype = (pkt[next] << 8) | pkt[next + 1];
        int qclass = (pkt[next + 2] << 8) | pkt[next + 3];
        off = next + 4;
        if (qclass & 0x8000) {
            legacy_unicast = 1;   /* QU: reply by unicast */
        }
        int any = (qtype == T_ANY);
        if ((any || qtype == T_PTR || qtype == T_SRV || qtype == T_TXT) &&
            strcmp(name, "_airplay._tcp.local") == 0) {
            want_ap = 1;
        } else if ((any || qtype == T_PTR || qtype == T_SRV || qtype == T_TXT) &&
                   strcmp(name, "_raop._tcp.local") == 0) {
            want_raop = 1;
        } else if (strcasecmp(name, d->airplay_fqdn) == 0) {
            want_ap = 1;
        } else if (strcasecmp(name, d->raop_fqdn) == 0) {
            want_raop = 1;
        } else if ((any || qtype == T_A || qtype == 28) &&
                   strcasecmp(name, d->host_name) == 0) {
            want_host = 1;
        } else if ((any || qtype == T_PTR) &&
                   strcmp(name, "_services._dns-sd._udp.local") == 0) {
            want_services = 1;
        }
    }
    if (!want_ap && !want_raop && !want_host && !want_services) {
        return;
    }

    unsigned char out[MDNS_PACKET_MAX];
    unsigned char out2[MDNS_PACKET_MAX];
    int out_len = 0;
    int out2_len = 0;
    pthread_mutex_lock(&d->lock);
    if (fd < 0 || !active_records(d)) {
        pthread_mutex_unlock(&d->lock);
        return;
    }
    if (want_ap && !d->airplay_registered) {
        want_ap = 0;
    }
    if (want_raop && !d->raop_registered) {
        want_raop = 0;
    }
    if (want_services) {
        out_len = build_services_answer(out, want_ap, want_raop);
        if (want_ap || want_raop || want_host) {
            out2_len = build_announce(d, out2, family, want_ap, want_raop, want_host,
                                      MDNS_TTL_SERVICE, 0, addr4);
        }
    } else {
        out_len = build_announce(d, out, family, want_ap, want_raop, want_host,
                                 MDNS_TTL_SERVICE, 0, addr4);
    }
    if (out_len > 12) {
        out[0] = pkt[0];
        out[1] = pkt[1];
        if (legacy_unicast && srclen > 0 && src != NULL) {
            send_packet_to(fd, family, out, out_len, src, srclen);
        } else {
            send_packet(fd, family, out, out_len);
        }
    }
    if (out2_len > 12) {
        out2[0] = pkt[0];
        out2[1] = pkt[1];
        if (legacy_unicast && srclen > 0 && src != NULL) {
            send_packet_to(fd, family, out2, out2_len, src, srclen);
        } else {
            send_packet(fd, family, out2, out2_len);
        }
    }
    pthread_mutex_unlock(&d->lock);
}

/* Link/address removal can be shorter than the interface scan interval and
 * the replacement Wi-Fi may assign exactly the same address. A kernel route
 * notification retires that membership. Sandboxed runtimes can deny netlink;
 * snapshot polling remains available there. */
#ifdef __linux__
static int watch_interfaces(void) {
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (fd < 0) return -1;
    struct sockaddr_nl address = { .nl_family = AF_NETLINK,
                                   .nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR };
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int read_link_events(ohos_dnssd_t *d, int fd) {
    union { struct nlmsghdr align; unsigned char bytes[8192]; } buffer;
    struct sockaddr_nl src = {0};
    socklen_t size = sizeof(src);
    int length = (int) recvfrom(fd, buffer.bytes, sizeof(buffer.bytes), MSG_DONTWAIT,
                                (struct sockaddr *)&src, &size);
    if (length < 0 && errno == ENOBUFS) {
        for (int i = 0; i < d->n_ifaces; i++) d->ifaces[i].expired = 1;
        return 1;
    }
    if (length <= 0 || src.nl_pid != 0) return 0;
    int changed = 0;
    for (struct nlmsghdr *msg = (struct nlmsghdr *)buffer.bytes; NLMSG_OK(msg, length);
         msg = NLMSG_NEXT(msg, length)) {
        unsigned index;
        int lost;
        if ((msg->nlmsg_type == RTM_NEWADDR || msg->nlmsg_type == RTM_DELADDR) &&
            msg->nlmsg_len >= NLMSG_LENGTH(sizeof(struct ifaddrmsg))) {
            const struct ifaddrmsg *addr = NLMSG_DATA(msg);
            if (addr->ifa_family != AF_INET) continue;
            index = addr->ifa_index;
            lost = msg->nlmsg_type == RTM_DELADDR;
        } else if ((msg->nlmsg_type == RTM_NEWLINK || msg->nlmsg_type == RTM_DELLINK) &&
                   msg->nlmsg_len >= NLMSG_LENGTH(sizeof(struct ifinfomsg))) {
            const struct ifinfomsg *link = NLMSG_DATA(msg);
            index = (unsigned)link->ifi_index;
            lost = msg->nlmsg_type == RTM_DELLINK || !(link->ifi_flags & IFF_UP) ||
                   !(link->ifi_flags & IFF_RUNNING);
        } else continue;
        changed = 1;
        if (lost) {
            for (int i = 0; i < d->n_ifaces; i++) {
                if (d->ifaces[i].index == index) d->ifaces[i].expired = 1;
            }
        }
    }
    return changed;
}
#endif

static void *responder_thread(void *arg) {
    ohos_dnssd_t *d = (ohos_dnssd_t *) arg;
    long long last_announce = now_ms();
    long long last_refresh = last_announce;
#ifdef __linux__
    int watch = watch_interfaces();
#endif

    for (;;) {
        struct pollfd fds[MDNS_MAX_IFACES + 2];
        int nfds = 0;
        pthread_mutex_lock(&d->lock);
        if (d->stop_requested) {
            pthread_mutex_unlock(&d->lock);
            break;
        }
        for (int i = 0; i < d->n_ifaces; i++) {
            if (d->ifaces[i].fd >= 0) {
                fds[nfds].fd = d->ifaces[i].fd;
                fds[nfds].events = POLLIN;
                fds[nfds].revents = 0;
                nfds++;
            }
        }
        int fd6 = d->sock6;
        pthread_mutex_unlock(&d->lock);
        if (fd6 >= 0) {
            fds[nfds].fd = fd6;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }

        int count = nfds;
        int network_event = 0;
#ifdef __linux__
        if (watch >= 0) fds[count++] = (struct pollfd){ .fd = watch, .events = POLLIN };
#endif
        int ret = poll(fds, (nfds_t) count, 120);
#ifdef __linux__
        if (ret > 0 && watch >= 0 && fds[nfds].revents) {
            network_event = read_link_events(d, watch);
            if (fds[nfds].revents & (POLLHUP | POLLNVAL)) {
                close(watch);
                watch = -1;
            }
        }
#endif
        if (ret > 0) {
            for (int i = 0; i < nfds; i++) {
                if ((fds[i].revents & POLLIN) == 0) {
                    continue;
                }
                unsigned char buf[MDNS_PACKET_MAX];
                struct sockaddr_storage src;
                socklen_t srclen = sizeof(src);
                memset(&src, 0, sizeof(src));
                int n = (int) recvfrom(fds[i].fd, buf, sizeof(buf), MSG_DONTWAIT,
                                       (struct sockaddr *) &src, &srclen);
                if (n > 0) {
                    int family = (fd6 >= 0 && fds[i].fd == fd6) ? AF_INET6 : AF_INET;
                    pthread_mutex_lock(&d->lock);
                    int is_registered = d->airplay_registered || d->raop_registered;
                    pthread_mutex_unlock(&d->lock);
                    if (is_registered) {
                        handle_query(d, buf, n, family, fds[i].fd,
                                     (const struct sockaddr *) &src, srclen);
                    }
                }
            }
        }

        long long now = now_ms();
        if (network_event || now - last_refresh >= MDNS_REFRESH_MS || now < last_refresh) {
            last_refresh = now;
            if (refresh_interfaces(d)) last_announce = now;
        }
        long long elapsed_ms = now - last_announce;
        if (elapsed_ms >= MDNS_ANNOUNCE_MS) {
            last_announce = now;
            announce_all(d, MDNS_TTL_SERVICE);
        }
    }
#ifdef __linux__
    if (watch >= 0) close(watch);
#endif
    return NULL;
}

/* Ask for the candidate service and include our proposed SRV record so that
 * receivers starting together can agree who keeps the unnumbered name. */
static int build_probe(ohos_dnssd_t *d, unsigned char *packet) {
    memset(packet, 0, 12);
    write_u16(packet + 4, 1);
    write_u16(packet + 8, 1);
    int name_len = write_name(packet + 12, MDNS_PACKET_MAX - 16, d->airplay_fqdn);
    if (name_len < 0) {
        return -1;
    }
    int off = 12 + name_len;
    off += write_u16(packet + off, T_ANY);
    off += write_u16(packet + off, C_IN);
    int written = add_srv(packet, off, d->airplay_fqdn, d->host_name,
                          d->raop_registered ? d->raop_port : d->airplay_port, 120, 0, -1);
    return written < 0 ? -1 : off + written;
}

static unsigned read_u16(const unsigned char *data) {
    return ((unsigned) data[0] << 8) | data[1];
}

static int conflicting_service(const ohos_dnssd_t *d, const unsigned char *packet, int length) {
    if (length < 12) {
        return 0;
    }
    int response = (packet[2] & 0x80) != 0;
    unsigned questions = read_u16(packet + 4);
    unsigned answers = read_u16(packet + 6);
    unsigned authority = read_u16(packet + 8);
    unsigned additional = read_u16(packet + 10);
    char name[MDNS_NAME_MAX];
    int off = 12;
    for (unsigned i = 0; i < questions; i++) {
        off = read_name(packet, length, off, name, sizeof(name));
        if (off < 0 || off + 4 > length) {
            return 0;
        }
        off += 4;
    }

    unsigned port = d->raop_registered ? d->raop_port : d->airplay_port;
    for (unsigned i = 0; i < answers + authority + additional; i++) {
        off = read_name(packet, length, off, name, sizeof(name));
        if (off < 0 || off + 10 > length) {
            return 0;
        }
        unsigned type = read_u16(packet + off);
        unsigned rclass = read_u16(packet + off + 2) & 0x7fff;
        int goodbye = (packet[off + 4] | packet[off + 5] | packet[off + 6] | packet[off + 7]) == 0;
        unsigned size = read_u16(packet + off + 8);
        off += 10;
        if (size > (unsigned) (length - off)) {
            return 0;
        }
        if (!goodbye && type == T_SRV && rclass == C_IN && size >= 7 &&
            strcasecmp(name, d->airplay_fqdn) == 0 &&
            (response || (i >= answers && i < answers + authority))) {
            char target[MDNS_NAME_MAX];
            int end = read_name(packet, length, off + 6, target, sizeof(target));
            if (end == off + (int) size) {
                unsigned remote_port = read_u16(packet + off + 4);
                int order = strcasecmp(target, d->host_name);
                if (remote_port != port || order != 0) {
                    /* An established record wins. Between probes the later
                     * SRV record in canonical order wins (RFC 6762 §8.2). */
                    if (response || remote_port > port || (remote_port == port && order > 0)) {
                        return 1;
                    }
                }
            }
        }
        off += (int) size;
    }
    return 0;
}

static int claim_service_name(ohos_dnssd_t *d, ohos_dnssd_t *owner) {
    struct pollfd sockets[MDNS_MAX_IFACES + 1];
    int families[MDNS_MAX_IFACES + 1];
    int count = 0;
    for (int i = 0; i < d->n_ifaces; i++) {
        if (d->ifaces[i].fd >= 0) {
            sockets[count] = (struct pollfd) { .fd = d->ifaces[i].fd, .events = POLLIN };
            families[count++] = AF_INET;
        }
    }
    if (d->sock6 >= 0) {
        sockets[count] = (struct pollfd) { .fd = d->sock6, .events = POLLIN };
        families[count++] = AF_INET6;
    }
    for (unsigned number = 1; number <= MDNS_NAME_CHOICES; number++) {
        set_candidate_names(d, number);
        unsigned char query[MDNS_PACKET_MAX];
        int length = build_probe(d, query);
        if (length < 0) {
            return -1;
        }
        int conflict = 0;
        for (int probe = 0; probe < 3 && !conflict; probe++) {
            pthread_mutex_lock(&owner->lock);
            int stopping = owner->stop_requested;
            pthread_mutex_unlock(&owner->lock);
            if (stopping) return -1;
            for (int i = 0; i < count; i++) {
                send_packet(sockets[i].fd, families[i], query, length);
            }
            long long deadline = now_ms() + 250;
            long long remaining;
            while (!conflict && (remaining = deadline - now_ms()) > 0) {
                int ready = poll(sockets, (nfds_t) count, (int) remaining);
                if (ready <= 0) {
                    break;
                }
                for (int i = 0; i < count && !conflict; i++) {
                    if (sockets[i].revents & POLLIN) {
                        unsigned char reply[MDNS_PACKET_MAX];
                        int size = (int) recv(sockets[i].fd, reply, sizeof(reply), MSG_DONTWAIT);
                        conflict = conflicting_service(d, reply, size);
                    }
                }
            }
        }
        if (!conflict) {
            return 0;
        }
    }
    cast_notify_log(LOGGER_ERR, "[net] no free AirPlay service name");
    return -1;
}

static int find_iface(const mdns_iface4 *ifaces, int count, const mdns_iface4 *key) {
    for (int i = 0; i < count; i++) {
        if (!ifaces[i].expired && ifaces[i].addr == key->addr && ifaces[i].index == key->index &&
            strcmp(ifaces[i].name, key->name) == 0) return i;
    }
    return -1;
}

/* Called once before starting the worker, then exclusively by that worker.
 * Stage new memberships privately while readers continue to see the last claim. */
static int refresh_interfaces(ohos_dnssd_t *d) {
    mdns_iface4 observed[MDNS_MAX_IFACES];
    int count = enumerate_ifaces4(observed);
    if (count < 0) {
        if (d->n_ifaces && d->ifaces[0].name[0]) return 0;
        /* Retain discovery on platforms where getifaddrs is unavailable. */
        uint32_t addr = detect_local_ipv4();
        count = addr ? 1 : 0;
        observed[0] = (mdns_iface4){ .addr = addr, .mask = htonl(0xffffff00), .fd = -1 };
    }

    pthread_mutex_lock(&d->lock);
    d->lan_present = count > 0;
    for (int i = 0; i < d->n_ifaces; ++i) {
        mdns_iface4 *link = &d->ifaces[i];
        if (link->expired || find_iface(observed, count, link) < 0) link->advertised = 0;
    }
    pthread_mutex_unlock(&d->lock);
    ohos_dnssd_t probe = {0};
    int added = 0, changed = 0;
    for (int i = 0; i < count; i++) {
        mdns_iface4 link = observed[i];
        int old = find_iface(d->ifaces, d->n_ifaces, &link);
        if (old >= 0) {
            link.fd = d->ifaces[old].fd;
            if (link.mask != d->ifaces[old].mask) changed = 1;
        } else {
            link.fd = open_socket4(link.addr);
            if (link.fd < 0) continue;  /* Retry just this interface on the next scan. */
            added = 1;
        }
        probe.ifaces[probe.n_ifaces++] = link;
    }
    changed |= added || probe.n_ifaces != d->n_ifaces;
    /* The IPv6 membership uses the default interface. Renew it when the LAN
     * changes and retry failed joins; the advertised host endpoints are IPv4. */
    probe.sock6 = d->sock6;
    if (changed || probe.sock6 < 0) {
        probe.sock6 = open_socket6();
        if (probe.sock6 < 0) probe.sock6 = -1;
    }
    int new6 = probe.sock6 >= 0 && probe.sock6 != d->sock6;
    if (!changed && !new6) {
        /* A joined socket can temporarily reject the multicast announcement.
         * Retry on the normal interface scan without restarting the listener. */
        pthread_mutex_lock(&d->lock);
        for (int i = 0; !d->stop_requested && d->airplay_registered && i < d->n_ifaces; ++i) {
            mdns_iface4 *link = &d->ifaces[i];
            if (!link->advertised) {
                link->advertised = announce_on(d, link->fd, AF_INET, link->addr,
                                               MDNS_TTL_SERVICE, active_records(d));
            }
        }
        pthread_mutex_unlock(&d->lock);
        return 0;
    }

    pthread_mutex_lock(&d->lock);
    probe.pub = d->pub;
    memcpy(probe.hardware_id, d->hardware_id, sizeof(probe.hardware_id));
    probe.raop_registered = d->raop_registered;
    probe.raop_port = d->raop_port;
    probe.airplay_port = d->airplay_port;
    pthread_mutex_unlock(&d->lock);

    int claimed = 0;
    if (added || new6) claimed = claim_service_name(&probe, d) == 0;
    if (!claimed && (added || new6)) {
        /* Keep previously claimed memberships that still exist. Failed
         * candidates must never answer under an unclaimed service name. */
        int kept = 0;
        for (int i = 0; i < probe.n_ifaces; i++) {
            if (find_iface(d->ifaces, d->n_ifaces, &probe.ifaces[i]) < 0) close(probe.ifaces[i].fd);
            else probe.ifaces[kept++] = probe.ifaces[i];
        }
        probe.n_ifaces = kept;
        if (new6) close(probe.sock6);
        probe.sock6 = changed ? -1 : d->sock6;
    }

    pthread_mutex_lock(&d->lock);
    int renamed = claimed && probe.name_number != d->name_number;
    for (int i = 0; i < d->n_ifaces; i++) {
        mdns_iface4 *old = &d->ifaces[i];
        int match = find_iface(probe.ifaces, probe.n_ifaces, old);
        int removed = match < 0 || probe.ifaces[match].fd != old->fd;
        if (removed || renamed) announce_on(d, old->fd, AF_INET, old->addr, 0, active_records(d));
        if (removed) close(old->fd);
    }
    if (d->sock6 != probe.sock6 || renamed) announce_on(d, d->sock6, AF_INET6, 0, 0, active_records(d));
    if (d->sock6 >= 0 && d->sock6 != probe.sock6) close(d->sock6);
    d->sock6 = probe.sock6;
    d->n_ifaces = probe.n_ifaces;
    memcpy(d->ifaces, probe.ifaces, probe.n_ifaces * sizeof(mdns_iface4));
    if (renamed) {
        set_candidate_names(d, probe.name_number);
        char *slot = d->published_names[d->name_number - 1];
        if (!slot[0]) strcpy(slot, d->airplay_instance);
    }
    if (!d->stop_requested) announce_all_locked(d, MDNS_TTL_SERVICE, active_records(d));
    pthread_mutex_unlock(&d->lock);
    return 1;
}

static void close_memberships(ohos_dnssd_t *d) {
    for (int i = 0; i < d->n_ifaces; i++) close(d->ifaces[i].fd);
    d->n_ifaces = 0;
    if (d->sock6 >= 0) close(d->sock6);
    d->sock6 = -1;
}

static int start_responder(ohos_dnssd_t *d) {
    if (d->running) return 0;
    d->stop_requested = 0;
    refresh_interfaces(d);
    /* In airplane mode the listener and worker still start; the first usable
     * LAN can be claimed without restarting AirPlay or its TCP listener. */
    if (pthread_create(&d->thread, NULL, responder_thread, d) != 0) {
        close_memberships(d);
        return -1;
    }
    d->running = 1;
    return 0;
}

static void stop_responder(ohos_dnssd_t *d) {
    pthread_mutex_lock(&d->lock);
    int running = d->running;
    d->stop_requested = 1;
    pthread_mutex_unlock(&d->lock);
    if (running) pthread_join(d->thread, NULL);
    pthread_mutex_lock(&d->lock);
    close_memberships(d);
    d->running = 0;
    pthread_mutex_unlock(&d->lock);
}
/* ---------------------------------------------------------- dnssd.h API */

void *dnssd_private_init(dnssd_t *dnssd_public, int *error) {
    if (error) {
        *error = DNSSD_ERROR_NOERROR;
    }
    if (!dnssd_public) {
        if (error) *error = DNSSD_ERROR_OUTOFMEM;
        return NULL;
    }
    ohos_dnssd_t *d = (ohos_dnssd_t *) calloc(1, sizeof(ohos_dnssd_t));
    if (!d) {
        if (error) *error = DNSSD_ERROR_OUTOFMEM;
        return NULL;
    }
    d->pub = dnssd_public;
    d->n_ifaces = 0;
    d->sock6 = -1;
    pthread_mutex_init(&d->lock, NULL);

    if (!dnssd_public->hw_addr || dnssd_public->hw_addr_len <= 0 ||
        dnssd_public->hw_addr_len > MAX_HWADDR_LEN ||
        utils_hwaddr_raop(d->hardware_id, sizeof(d->hardware_id), dnssd_public->hw_addr,
                          dnssd_public->hw_addr_len) < 0) {
        if (error) *error = DNSSD_ERROR_HWADDRLEN;
        pthread_mutex_destroy(&d->lock);
        free(d);
        return NULL;
    }
    set_candidate_names(d, 1);
    strcpy(d->published_names[0], d->airplay_instance);
    return (void *) d;
}

void dnssd_private_destroy(void *private_data) {
    ohos_dnssd_t *d = (ohos_dnssd_t *) private_data;
    if (!d) {
        return;
    }
    stop_responder(d);
    pthread_mutex_destroy(&d->lock);
    free(d);
}

static int build_raop_txt(ohos_dnssd_t *d) {
    dnssd_t *p = d->pub;
    /* feat_all mirrors UxPlay's 64-bit feature word so ft stays consistent with
     * the _airplay features TXT value. */
    char features[22];
    const char *pw = "false";
    const char *sf = RAOP_SF;
    switch (p->pin_pw) {
    case 1:
        pw = "true";
        sf = "0x8c";
        break;
    case 2:
    case 3:
        pw = "true";
        sf = "0x84";
        break;
    default:
        break;
    }
    snprintf(features, sizeof(features), "0x%X,0x%X",
             (unsigned int) p->features1, (unsigned int) p->features2);
    (void) 0;
    d->raop_txt_len = 0;
    if (txt_add(d->raop_txt, &d->raop_txt_len, "ch", RAOP_CH) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "cn", RAOP_CN) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "da", RAOP_DA) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "et", RAOP_ET) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "vv", RAOP_VV) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "ft", features) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "am", GLOBAL_MODEL) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "md", RAOP_MD) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "rhd", RAOP_RHD) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "pw", pw) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "sf", sf) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "sr", RAOP_SR) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "ss", RAOP_SS) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "sv", RAOP_SV) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "tp", RAOP_TP) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "txtvers", RAOP_TXTVERS) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "vs", RAOP_VS) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "vn", RAOP_VN) ||
        txt_add(d->raop_txt, &d->raop_txt_len, "pk", p->pk ? p->pk : "")) {
        return -1;
    }
    return 0;
}

static int build_airplay_txt(ohos_dnssd_t *d) {
    dnssd_t *p = d->pub;
    char device_id[24];
    char features[22];
    if (utils_hwaddr_airplay(device_id, sizeof(device_id), p->hw_addr, p->hw_addr_len) < 0) {
        return -1;
    }
    snprintf(features, sizeof(features), "0x%X,0x%X",
             (unsigned int) p->features1, (unsigned int) p->features2);
    d->airplay_txt_len = 0;
    if (txt_add(d->airplay_txt, &d->airplay_txt_len, "deviceid", device_id) ||
        txt_add(d->airplay_txt, &d->airplay_txt_len, "features", features) ||
        txt_add(d->airplay_txt, &d->airplay_txt_len, "pw", p->pin_pw ? "true" : "false") ||
        txt_add(d->airplay_txt, &d->airplay_txt_len, "flags", "0x4") ||
        txt_add(d->airplay_txt, &d->airplay_txt_len, "model", GLOBAL_MODEL) ||
        txt_add(d->airplay_txt, &d->airplay_txt_len, "pk", p->pk ? p->pk : "") ||
        (p->pairing_id[0] && txt_add(d->airplay_txt, &d->airplay_txt_len, "pi", p->pairing_id)) ||
        txt_add(d->airplay_txt, &d->airplay_txt_len, "srcvers", AIRPLAY_SRCVERS) ||
        txt_add(d->airplay_txt, &d->airplay_txt_len, "vv", AIRPLAY_VV)) {
        return -1;
    }
    return 0;
}

int dnssd_register_raop(dnssd_t *dnssd_public, unsigned short port) {
    if (!dnssd_public || !dnssd_public->dnssd_private) {
        return -1;
    }
    ohos_dnssd_t *d = (ohos_dnssd_t *) dnssd_public->dnssd_private;
    pthread_mutex_lock(&d->lock);
    int built = build_raop_txt(d);
    if (built == 0) {
        d->raop_port = port;
        d->raop_registered = 1;
    }
    pthread_mutex_unlock(&d->lock);
    if (built != 0) {
        return -1;
    }
    int started = start_responder(d);
    if (started == 0) {
        announce_all(d, MDNS_TTL_SERVICE);
    }
    return started;
}

int dnssd_register_airplay(dnssd_t *dnssd_public, unsigned short port) {
    if (!dnssd_public || !dnssd_public->dnssd_private) {
        return -1;
    }
    ohos_dnssd_t *d = (ohos_dnssd_t *) dnssd_public->dnssd_private;
    pthread_mutex_lock(&d->lock);
    int built = build_airplay_txt(d);
    if (built == 0) {
        d->airplay_port = port;
        d->airplay_registered = 1;
    }
    pthread_mutex_unlock(&d->lock);
    if (built != 0) {
        return -1;
    }
    int started = start_responder(d);
    if (started == 0) {
        announce_all(d, MDNS_TTL_SERVICE);
    }
    return started;
}

static void unregister_service(dnssd_t *service, unsigned record) {
    if (!service || !service->dnssd_private) return;
    ohos_dnssd_t *d = service->dnssd_private;
    pthread_mutex_lock(&d->lock);
    unsigned before = active_records(d);
    if (record == RECORD_RAOP) d->raop_registered = 0;
    else d->airplay_registered = 0;
    unsigned remaining = active_records(d);
    if (before & record) {
        announce_all_locked(d, 0, remaining ? record : record | RECORD_HOST);
    }
    pthread_mutex_unlock(&d->lock);
    if (!remaining) stop_responder(d);
}

void dnssd_unregister_raop(dnssd_t *service) {
    unregister_service(service, RECORD_RAOP);
}

void dnssd_unregister_airplay(dnssd_t *service) {
    unregister_service(service, RECORD_AIRPLAY);
}

const char *dnssd_get_raop_txt(dnssd_t *dnssd_public, int *length) {
    if (!dnssd_public || !dnssd_public->dnssd_private) {
        if (length) *length = 0;
        return NULL;
    }
    ohos_dnssd_t *d = (ohos_dnssd_t *) dnssd_public->dnssd_private;
    if (length) *length = d->raop_txt_len;
    return (const char *) d->raop_txt;
}

const char *dnssd_get_airplay_txt(dnssd_t *dnssd_public, int *length) {
    if (!dnssd_public || !dnssd_public->dnssd_private) {
        if (length) *length = 0;
        return NULL;
    }
    ohos_dnssd_t *d = (ohos_dnssd_t *) dnssd_public->dnssd_private;
    if (length) *length = d->airplay_txt_len;
    return (const char *) d->airplay_txt;
}
int dnssd_get_discovery(dnssd_t *service, const char **advertised_name) {
    if (advertised_name) *advertised_name = NULL;
    if (!service || !service->dnssd_private) return DNSSD_UNKNOWN;
    ohos_dnssd_t *d = service->dnssd_private;
    pthread_mutex_lock(&d->lock);
    int state = DNSSD_UNKNOWN;
    if (d->airplay_registered && !d->stop_requested) {
        state = d->lan_present ? DNSSD_PUBLISHING : DNSSD_OFFLINE;
        for (int i = 0; i < d->n_ifaces; ++i) {
            if (!d->ifaces[i].advertised) continue;
            state = DNSSD_ADVERTISED;
            if (advertised_name) *advertised_name = d->published_names[d->name_number - 1];
            break;
        }
    }
    pthread_mutex_unlock(&d->lock);
    return state;
}

const char *dnssd_get_name(dnssd_t *dnssd_public, int *length) {
    if (!dnssd_public) {
        if (length) *length = 0;
        return NULL;
    }
    ohos_dnssd_t *d = (ohos_dnssd_t *) dnssd_public->dnssd_private;
    const char *name = dnssd_public->name;
    if (d) {
        pthread_mutex_lock(&d->lock);
        name = d->published_names[d->name_number - 1];
        pthread_mutex_unlock(&d->lock);
    }
    if (length) *length = (int) strlen(name);
    return name;
}

const char *dnssd_get_hw_addr(dnssd_t *dnssd_public, int *length) {
    if (!dnssd_public) {
        if (length) *length = 0;
        return NULL;
    }
    if (length) *length = dnssd_public->hw_addr_len;
    return dnssd_public->hw_addr;
}

void dnssd_set_airplay_features(dnssd_t *dnssd_public, int bit, int val) {
    if (!dnssd_public || bit < 0) {
        return;
    }
    uint64_t feature = 0;
    if (bit < 32) {
        feature = (uint64_t) 1 << bit;
        if (val) {
            dnssd_public->features1 |= (uint32_t) feature;
        } else {
            dnssd_public->features1 &= ~((uint32_t) feature);
        }
    } else if (bit < 64) {
        feature = (uint64_t) 1 << (bit - 32);
        if (val) {
            dnssd_public->features2 |= (uint32_t) feature;
        } else {
            dnssd_public->features2 &= ~((uint32_t) feature);
        }
    }
}

uint64_t dnssd_get_airplay_features(dnssd_t *dnssd_public) {
    if (!dnssd_public) {
        return 0;
    }
    return ((uint64_t) dnssd_public->features2 << 32) | dnssd_public->features1;
}

void dnssd_set_pk(dnssd_t *dnssd_public, char *pk_str) {
    if (dnssd_public) {
        dnssd_bind_pairing_key(dnssd_public, pk_str);
    }
}

/* No daemon socket to service on HarmonyOS. */
int dnssd_get_service_fd(dnssd_t *dnssd, int service) {
    (void) dnssd;
    (void) service;
    return -1;
}

int dnssd_process_service(dnssd_t *dnssd, int service) {
    (void) dnssd;
    (void) service;
    return -1;
}

void dnssd_destroy(dnssd_t *dnssd_public) {
    if (!dnssd_public) {
        return;
    }
    if (dnssd_public->dnssd_private) {
        dnssd_private_destroy(dnssd_public->dnssd_private);
        dnssd_public->dnssd_private = NULL;
    }
    free(dnssd_public->name);
    free(dnssd_public->hw_addr);
    free(dnssd_public);
}

void dnssd_error_text(int *dnssd_error, const char *appname) {
    printf("*** dnssd_implementation: internal, built-in mDNS responder\n");
    printf("*** setup or start of the responder failed; check UDP port 5353 and multicast access\n");
    if (dnssd_error && *dnssd_error != DNSSD_ERROR_NOERROR) {
        printf("*** %s: socket error %d (%s)\n", appname ? appname : "dnssd",
               -*dnssd_error, strerror(-*dnssd_error));
    }
}

/* Matches the reference dnssd front end: validates the name and forwards to the
 * backend, then registers the generated public key once the RAOP server has one. */
dnssd_t *dnssd_init(const char *name, int name_len, const char *hw_addr,
                    int hw_addr_len, unsigned char pin_pw, int *error) {
    if (error) {
        *error = DNSSD_ERROR_NOERROR;
    }
    if (!name || name_len <= 0 || (int) strlen(name) != name_len) {
        if (error) *error = DNSSD_ERROR_BADNAME;
        return NULL;
    }
    if (!hw_addr || hw_addr_len <= 0) {
        if (error) *error = DNSSD_ERROR_HWADDRLEN;
        return NULL;
    }
    dnssd_t *dnssd = (dnssd_t *) calloc(1, sizeof(dnssd_t));
    if (!dnssd) {
        if (error) *error = DNSSD_ERROR_OUTOFMEM;
        return NULL;
    }
    dnssd->name = strdup(name);
    dnssd->name_len = name_len;
    dnssd->hw_addr = (char *) malloc((size_t) hw_addr_len);
    if (!dnssd->name || !dnssd->hw_addr) {
        if (error) *error = DNSSD_ERROR_OUTOFMEM;
        free(dnssd->name);
        free(dnssd->hw_addr);
        free(dnssd);
        return NULL;
    }
    memcpy(dnssd->hw_addr, hw_addr, (size_t) hw_addr_len);
    dnssd->hw_addr_len = hw_addr_len;
    dnssd->pin_pw = pin_pw;
    dnssd->features1 = 0;
    dnssd->features2 = 0;
    dnssd->pk = NULL;
    dnssd->dnssd_private = dnssd_private_init(dnssd, error);
    if (!dnssd->dnssd_private) {
        free(dnssd->name);
        free(dnssd->hw_addr);
        free(dnssd);
        return NULL;
    }
    return dnssd;
}

static int open_socket4(uint32_t iface_addr) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -errno;
    }
    int one = 1;
    unsigned char ttl = 255;
    unsigned char loop = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
#ifdef IP_MULTICAST_ALL
    int zero = 0;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_ALL, &zero, sizeof(zero));
#endif
    if (iface_addr) {
        struct in_addr iface;
        iface.s_addr = iface_addr;
        if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof(iface)) != 0) {
            int e = -errno;
            close(fd);
            return e;
        }
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(MDNS_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *) &addr, sizeof(addr)) != 0) {
        int e = -errno;
        close(fd);
        return e;
    }
    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    inet_pton(AF_INET, MDNS_GROUP4, &mreq.imr_multiaddr);
    mreq.imr_interface.s_addr = iface_addr ? iface_addr : htonl(INADDR_ANY);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
        /* No INADDR_ANY fallback: with several sockets that would join the group
         * on the default route too and deliver every packet repeatedly. */
        int e = -errno;
        close(fd);
        return e;
    }
    return fd;
}

static int open_socket6(void) {
    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -errno;
    }
    int one = 1;
    unsigned char hops = 255;
    unsigned char loop = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
    setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &hops, sizeof(hops));
    setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, &loop, sizeof(loop));
    struct sockaddr_in6 addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(MDNS_PORT);
    addr.sin6_addr = in6addr_any;
    if (bind(fd, (struct sockaddr *) &addr, sizeof(addr)) != 0) {
        int e = -errno;
        close(fd);
        return e;
    }
    struct ipv6_mreq mreq6;
    memset(&mreq6, 0, sizeof(mreq6));
    inet_pton(AF_INET6, MDNS_GROUP6, &mreq6.ipv6mr_multiaddr);
    mreq6.ipv6mr_interface = 0;
    if (setsockopt(fd, IPPROTO_IPV6, IPV6_JOIN_GROUP, &mreq6, sizeof(mreq6)) != 0) {
        int e = -errno;
        close(fd);
        return e;
    }
    return fd;
}

static void send_packet_to(int fd, int family, const unsigned char *pkt, int len,
                           const struct sockaddr *to, socklen_t tolen) {
    if (fd < 0 || len <= 0 || to == NULL) {
        return;
    }
    (void) family;
    if (sendto(fd, pkt, (size_t) len, MSG_DONTWAIT, to, tolen) < 0) {
        cast_notify_log(LOGGER_WARNING, "[net] unicast mDNS reply failed");
    }
}

/* Loopback / LAN self-test: a query that arrives on a socket bound to 0.0.0.0 may
 * have been sent to an address we do not own (127.0.0.1, another local alias), so the
 * multicast reply would never reach the sender. Answer the sender directly instead. */
static int send_packet(int fd, int family, const unsigned char *pkt, int len) {
    if (fd < 0 || len <= 0) {
        return 0;
    }
    int rc;
    if (family == AF_INET) {
        struct sockaddr_in to;
        memset(&to, 0, sizeof(to));
        to.sin_family = AF_INET;
        to.sin_port = htons(MDNS_PORT);
        inet_pton(AF_INET, MDNS_GROUP4, &to.sin_addr);
        rc = (int) sendto(fd, pkt, (size_t) len, MSG_DONTWAIT, (struct sockaddr *) &to, sizeof(to));
        if (rc < 0) {
            cast_notify_log(LOGGER_WARNING, "[net] mDNS send failed");
        }
    } else {
        struct sockaddr_in6 to;
        memset(&to, 0, sizeof(to));
        to.sin6_family = AF_INET6;
        to.sin6_port = htons(MDNS_PORT);
        inet_pton(AF_INET6, MDNS_GROUP6, &to.sin6_addr);
        rc = (int) sendto(fd, pkt, (size_t) len, MSG_DONTWAIT, (struct sockaddr *) &to, sizeof(to));
    }
    return rc == len;
}

/* True for interfaces that can carry mDNS: up, multicast-capable, IPv4, not loopback.
 * Exclude cellular, virtual and compatibility-container interfaces. Their
 * addresses are unreachable by LAN clients.
 */
static int iface_usable(const char *name, unsigned int flags, uint32_t addr) {
    static const char *skip_prefix[] = { "rmnet", "dummy", "ifb", "p2p", "sit", "ip6tnl", "ip_vti",
                                         "nan", "chba", "anco", "lo", NULL };
    if (!name || !addr) {
        return 0;
    }
    if (flags & IFF_LOOPBACK) {
        return 0;
    }
    if (flags & IFF_UP) {
        /* ok */
    } else {
        return 0;
    }
    if ((flags & IFF_MULTICAST) == 0) {
        return 0;
    }
    for (int i = 0; skip_prefix[i]; i++) {
        size_t n = strlen(skip_prefix[i]);
        if (strncmp(name, skip_prefix[i], n) == 0) {
            return 0;
        }
    }
    return 1;
}

/* Enumerate every IPv4 interface the app may be discovered on. A phone can be a
 * hotspot and a Wi-Fi client on separate subnets at the same time;
 * picking just the default route left the hotspot side invisible to AirPlay senders. */
static int enumerate_ifaces4(mdns_iface4 *ifaces) {
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) return -1;
    int count = 0;
    for (struct ifaddrs *ifa = list; ifa && count < MDNS_MAX_IFACES; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        uint32_t addr = ((struct sockaddr_in *) ifa->ifa_addr)->sin_addr.s_addr;
        if (!iface_usable(ifa->ifa_name, ifa->ifa_flags, addr)) continue;
#ifdef __linux__
        /* A disconnected link can retain its IPv4 address and IFF_UP. Do not
         * complete collision probing on it until multicast can reach a peer. */
        if (!(ifa->ifa_flags & IFF_RUNNING)) continue;
#endif
        mdns_iface4 link = { .addr = addr, .mask = htonl(0xffffff00), .fd = -1 };
        link.index = if_nametoindex(ifa->ifa_name);
        snprintf(link.name, sizeof(link.name), "%s", ifa->ifa_name);
        if (find_iface(ifaces, count, &link) >= 0) continue;
        if (ifa->ifa_netmask && ifa->ifa_netmask->sa_family == AF_INET)
            link.mask = ((struct sockaddr_in *) ifa->ifa_netmask)->sin_addr.s_addr;
        ifaces[count++] = link;
    }
    if (list) freeifaddrs(list);
    return count;
}

/* A unicast question can arrive on any socket bound to INADDR_ANY.
 * Prefer the interface on the sender's subnet over the receiving socket. */
static int iface_index_for_peer(const ohos_dnssd_t *d, int fd, uint32_t peer) {
    int fallback = -1;
    int best = -1;
    uint32_t best_mask = 0;
    for (int i = 0; i < d->n_ifaces; i++) {
        if (d->ifaces[i].fd < 0) continue;
        if (d->ifaces[i].fd == fd) fallback = i;
        uint32_t mask = d->ifaces[i].mask;
        if (peer && (peer & mask) == (d->ifaces[i].addr & mask) &&
            (best < 0 || ntohl(mask) > best_mask ||
             (ntohl(mask) == best_mask && d->ifaces[i].fd == fd))) {
            best = i;
            best_mask = ntohl(mask);
        }
    }
    return best >= 0 ? best : fallback;
}
