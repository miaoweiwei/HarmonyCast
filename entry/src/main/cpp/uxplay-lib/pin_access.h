#ifndef FLOWCAST_PIN_ACCESS_H
#define FLOWCAST_PIN_ACCESS_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

enum { PIN_LIFETIME_SECONDS = 120 };

static inline uint64_t pin_monotonic_seconds(void) {
    struct timespec now;
    return clock_gettime(CLOCK_MONOTONIC, &now) == 0 ? (uint64_t)now.tv_sec : UINT64_MAX;
}

enum { ACCESS_OPEN = 0, ACCESS_PAIRED = 1, ACCESS_SESSION_CODE = 2 };
typedef enum { PIN_DENIED, PIN_PREFLIGHT, PIN_DIGEST_CHALLENGE, PIN_AUTHORIZED } pin_access_t;

// A discovery/crypto exchange cannot acquire a display or control an existing session.
static inline pin_access_t pin_request_access(int mode, bool authenticated, const char *protocol,
                                              const char *method, const char *url, bool http_stream) {
    if (mode == ACCESS_OPEN) return PIN_AUTHORIZED;
    if (!strcmp(protocol, "RTSP/1.0") && !http_stream) {
        if (!strcmp(method, "OPTIONS") || (!strcmp(method, "GET") &&
            (!strcmp(url, "/info") || !strncmp(url, "/info?", 6)))) return PIN_PREFLIGHT;
        if (!strcmp(method, "POST")) {
            if (mode == ACCESS_PAIRED && (!strcmp(url, "/pair-pin-start") ||
                !strcmp(url, "/pair-setup-pin") || !strcmp(url, "/pair-verify"))) return PIN_PREFLIGHT;
            if (mode == ACCESS_SESSION_CODE) {
                if (!strcmp(url, "/fp-setup")) return PIN_PREFLIGHT;
                if (!strncmp(url, "/pair-", 6)) return PIN_DENIED;
            }
        }
        if (mode == ACCESS_SESSION_CODE && !authenticated && !strcmp(method, "SETUP"))
            return PIN_DIGEST_CHALLENGE;
    }
    return authenticated ? PIN_AUTHORIZED : PIN_DENIED;
}
#endif
