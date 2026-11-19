#ifndef CAST_BRIDGE_H
#define CAST_BRIDGE_H

#include <stdint.h>
#include <stdbool.h>

/* Video frame info pushed to ArkTS when the client starts (or restarts) mirroring. */
typedef struct cast_video_info_s {
    int is_h265;
    int width_source;
    int height_source;
    int x_offset;
    int y_offset;
    int width;
    int height;
} cast_video_info_t;

/* Audio stream format, as announced by the client through audio_get_format. */
typedef struct cast_audio_format_s {
    int ct;           /* compression type: 2 = ALAC, 4/8 = AAC / AAC-ELD, else PCM */
    int spf;          /* samples per frame */
    int sample_rate;  /* 44100 or 48000 */
    int channels;     /* 2 */
} cast_audio_format_t;

/* Hooks implemented in napi_glue.cpp: they forward events to ArkTS.
 * C linkage matters: cast_server.cpp is C++ and would otherwise mangle these. */
#ifdef __cplusplus
extern "C" {
#endif
void cast_notify_video_info(const cast_video_info_t *info);
void cast_notify_video_frame(const unsigned char *data, int len, int is_h265, uint64_t presentation_ns);
void cast_notify_video_flush(void);
void cast_notify_video_pause(void);
void cast_notify_video_resume(void);
void cast_notify_audio_format(const cast_audio_format_t *fmt);
void cast_notify_audio_frame(const unsigned char *data, int len, int ct, uint64_t presentation_ns);
void cast_notify_audio_flush(void);
void cast_notify_audio_volume(double volume_db);
void cast_notify_conn_count(int count);
void cast_notify_client(const char *name, const char *model, const char *device_id);
void cast_notify_pin(const char *pin);
void cast_notify_mirror_running(int running);
void cast_notify_log(int level, const char *msg);

#ifdef __cplusplus
}
#endif

#endif
