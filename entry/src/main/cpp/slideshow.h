#ifndef FLOWCAST_SLIDESHOW_H
#define FLOWCAST_SLIDESHOW_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
typedef struct http_request_s http_request_t;

int slideshow_features(char **body, int *length, const char **type);
int slideshow_settings(http_request_t *request, unsigned *duration);
int slideshow_reply(char **body, int *length, const char **type);

// Called after control ownership has been established. A stopped generation
// remains observable on the matching event socket for its final notification.
void slideshow_start(const char *session_id, unsigned duration);
void slideshow_reset(void);
bool slideshow_active(void);
void slideshow_tick(void);
bool slideshow_event(const char *session_id, uint64_t *generation, const char **state, uint64_t *last_asset);

// The reverse transport authenticates the peer and matches the control session.
int slideshow_reverse_poll(void *connection, const char *session_id, char *packet, size_t capacity);
bool slideshow_reverse_response(void *connection, const char *session_id, int status, const void *body, size_t len);
void slideshow_reverse_disconnected(void *connection);
#ifdef __cplusplus
}
#endif
#endif
