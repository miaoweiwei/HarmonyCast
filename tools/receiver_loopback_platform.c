/* Linux host adapters for the Vision 5 receiver integration test. */
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <stdlib.h>
#include <sys/socket.h>

#include "audio_renderer.h"
#include "cast_bridge.h"

/* Keep the production DNS-SD responder offline. Its TXT records, naming,
 * registration and teardown still use the same implementation as the TV. */
int test_no_interfaces(struct ifaddrs **interfaces) {
    *interfaces = NULL;
    return 0;
}

int __real_socket(int family, int type, int protocol);

int __wrap_socket(int family, int type, int protocol) {
    if ((family == AF_INET || family == AF_INET6) && type == SOCK_STREAM)
        return __real_socket(family, type, protocol);
    errno = EAFNOSUPPORT;
    return -1;
}

int __real_bind(int fd, const struct sockaddr *addr, socklen_t len);

int __wrap_bind(int fd, const struct sockaddr *addr, socklen_t len) {
    if (addr->sa_family == AF_INET && len == sizeof(struct sockaddr_in)) {
        struct sockaddr_in local = *(const struct sockaddr_in *)addr;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        return __real_bind(fd, (const struct sockaddr *)&local, sizeof(local));
    }
    if (addr->sa_family == AF_INET6 && len == sizeof(struct sockaddr_in6)) {
        struct sockaddr_in6 local = *(const struct sockaddr_in6 *)addr;
        local.sin6_addr = in6addr_loopback;
        return __real_bind(fd, (const struct sockaddr *)&local, sizeof(local));
    }
    errno = EAFNOSUPPORT;
    return -1;
}

int __real_connect(int fd, const struct sockaddr *addr, socklen_t len);

int __wrap_connect(int fd, const struct sockaddr *addr, socklen_t len) {
    if (addr->sa_family == AF_INET && len == sizeof(struct sockaddr_in) &&
        ((const struct sockaddr_in *)addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
        return __real_connect(fd, addr, len);
    errno = ENETUNREACH;
    return -1;
}

/* No media is sent in this control-plane test. */
void audio_renderer_set_enabled(int enabled) { (void)enabled; }
void audio_renderer_destroy(void) {}
double audio_renderer_get_volume_db(void) { return 0.0; }
void cast_notify_audio_flush(void) {}
void cast_notify_audio_volume(double db) { (void)db; }
void cast_notify_audio_format(const cast_audio_format_t *format) { abort(); }
void cast_notify_audio_frame(const unsigned char *data, int len, int ct, uint64_t pts) { abort(); }
