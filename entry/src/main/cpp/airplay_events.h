#ifndef HC_AIRPLAY_EVENTS_H
#define HC_AIRPLAY_EVENTS_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    int ready, busy, status;
    int request_width, request_height, ack_width, ack_height;
    unsigned request_id, completed_id, session;
} airplay_event_status_t;
void airplay_events_set_display(void *owner, void *logger, const char *command, unsigned length);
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
