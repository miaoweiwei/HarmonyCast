#ifndef HC_AIRPLAY_EVENTS_H
#define HC_AIRPLAY_EVENTS_H
#include "display_profile.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Stable diagnostic codes; no packet bodies or peer identities are exposed. */
enum {
    HC_EVENT_CLOSE_NONE = 0, HC_EVENT_CLOSE_EOF = 1, HC_EVENT_CLOSE_IDLE_INPUT = 2,
    HC_EVENT_CLOSE_SOCKET = 3, HC_EVENT_CLOSE_OWNER = 4, HC_EVENT_CLOSE_SHUTDOWN = 5,
    HC_EVENT_CLOSE_TIMEOUT = 6, HC_EVENT_CLOSE_INVALID_REPLY = 7,
    HC_EVENT_CLOSE_REJECTED_REPLY = 8, HC_EVENT_CLOSE_REQUEST_IO = 9
};
typedef struct {
    int ready, busy, status;
    int request_width, request_height, ack_width, ack_height;
    unsigned request_id, completed_id, session;
    unsigned close_count, close_session;
    int close_reason, close_errno, close_bytes, close_kind;
} airplay_event_status_t;
/* Retain the uncapped configuration separately from the negotiated descriptor:
 * an initial 4K30 profile must not permanently cap a later 1080p request. */
void airplay_events_set_display(void *owner, void *logger, const char *command, unsigned length,
                                unsigned max_fps, unsigned refresh_rate);
unsigned short airplay_events_offer(void *owner, const char *peer, void *logger);
/* 0 queued; -1 invalid size; -2 no usable channel; -3 busy; -4 invalid descriptor. */
int airplay_events_request(int width, int height);
void airplay_events_get_status(airplay_event_status_t *status);
void airplay_events_owner_ended(void *owner);
void airplay_events_shutdown(void);
#ifdef __cplusplus
}
#endif
#endif
