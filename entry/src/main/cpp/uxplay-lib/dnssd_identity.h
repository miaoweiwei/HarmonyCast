/* Keep discovery and /info on the same identity across receiver restarts. */
#ifndef DNSSD_IDENTITY_H
#define DNSSD_IDENTITY_H

#include <openssl/sha.h>
#include <string.h>
#include "dnssd.h"

static inline void dnssd_bind_pairing_key(dnssd_t *service, char *key) {
    service->pk = key;
    service->pairing_id[0] = 0;
    if (!key || !*key) return;

    /* FlowCast publishes the canonical hex Ed25519 public key. Its SHA-256
       fingerprint supplies the custom bits of this version 8 UUID. */
    unsigned char digest[SHA256_DIGEST_LENGTH];
    if (!SHA256((const unsigned char *)key, strlen(key), digest)) return;
    digest[6] = (digest[6] & 0x0f) | 0x80;
    digest[8] = (digest[8] & 0x3f) | 0x80;
    static const char hex[] = "0123456789abcdef";
    char *next = service->pairing_id;
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) *next++ = '-';
        *next++ = hex[digest[i] >> 4];
        *next++ = hex[digest[i] & 15];
    }
    *next = 0;
}
#endif
