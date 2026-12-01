/* Linux host adapters for the Vision 5 receiver integration test. */
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <stdlib.h>
#include <string.h>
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

static int music_loopback;
void test_enable_music_loopback(void) { music_loopback = 1; }

int __wrap_socket(int family, int type, int protocol) {
    if (music_loopback && family == AF_INET && type == SOCK_DGRAM)
        return __real_socket(family, type, protocol);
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

ssize_t __real_send(int fd, const void *data, size_t len, int flags);

// Make the normal PTTH exchange exercise a real partial TCP write and EAGAIN.
ssize_t __wrap_send(int fd, const void *data, size_t len, int flags) {
    static _Thread_local int would_block_fd = -1;
    if (!(flags & MSG_DONTWAIT)) return __real_send(fd, data, len, flags);
    if (would_block_fd == fd) {
        would_block_fd = -1;
        errno = EAGAIN;
        return -1;
    }
    if (len >= 12 && !memcmp(data, "POST /event ", 12)) {
        would_block_fd = fd;
        len = 12;
    }
    return __real_send(fd, data, len, flags);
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
void cast_notify_audio_format(const cast_audio_format_t *format) {
    if (!music_loopback || format->ct != 4 || format->sample_rate != 48000 || format->channels != 2)
        abort();
}
void cast_notify_audio_frame(const unsigned char *data, int len, int ct, uint64_t pts) { abort(); }
