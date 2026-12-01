#ifndef FLOWCAST_DIRECT_VIDEO_H
#define FLOWCAST_DIRECT_VIDEO_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct http_request_s http_request_t;
/* The caller has checked session ownership and PIN access. The optional reply
 * body belongs to the caller and can be released with free(). */
int direct_video_request(http_request_t *request, const unsigned char *peer, int peer_len,
                         char **body, int *body_len, const char **content_type);
void direct_video_stop(void);

#ifdef __cplusplus
}
#endif
#endif
