#ifndef FLOWCAST_DIRECT_MEDIA_H
#define FLOWCAST_DIRECT_MEDIA_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct http_request_s http_request_t;

// Called after the HTTP connection satisfies the receiver's access policy.
// paired_key identifies the verified Ed25519 peer in paired mode (32 bytes).
int direct_media_request(void *connection, const unsigned char *peer, int peer_len, unsigned zone,
                         const unsigned char *paired_key, http_request_t *request,
                         char **body, int *body_len, const char **content_type);
int direct_media_poll_reverse(void *connection, char *out, size_t capacity);
bool direct_media_reverse_reply(void *connection, int status, const void *body, size_t length);
void direct_media_disconnected(void *connection);
void direct_media_reset(void);

#ifdef __cplusplus
}
#endif
#endif
