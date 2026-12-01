#ifndef CAST_SERVER_H
#define CAST_SERVER_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cast_config_s {
    const char *name;          /* friendly name shown in the AirPlay device list */
    const char *mac;           /* device id as aa:bb:cc:dd:ee:ff */
    const char *keyfile;       /* path of the persistent ed25519 key (may be "") */
    int width;                 /* requested mirror width, 0 = 1920 */
    int height;                /* requested mirror height, 0 = 1080 */
    int refresh_rate;          /* 0 = 60 */
    int max_fps;               /* 0 = 30 */
    int overscanned;           /* 0 = off */
    int audio_enabled;         /* 0 = local mute; AirPlay audio transport stays active */
    int pin;                   /* 0 = open, 1 = pair new sender, 2 = code every cast */
    int h265;                  /* 1 = advertise HEVC support */
    int log_level;             /* 0..8, 6 = info, 7 = debug */
    int tcp_ports[3];          /* {mirror_data, raop, airplay}; 0 = dynamic */
    int udp_ports[3];          /* {timing, control, data}; 0 = dynamic */
} cast_config_t;

/* 0 on success, negative on failure. */
int cast_start(const cast_config_t *config);
void cast_stop(void);
/* Check and close transport admission atomically. Returns 1 only if it stopped. */
int cast_stop_if_idle(void);
int cast_is_idle_for_restart(void);
int cast_is_running(void);
/* Returns 1 for a current four-digit challenge, otherwise writes an empty string. */
int cast_copy_pairing_pin(char out[5]);
/* Forget every saved sender for this base keyfile. Returns 1 on success
 * (including an empty registry), 0 on storage errors or a connected transport. */
int cast_clear_paired_devices(const char *keyfile);
/* Update only the next /info handshake; the current media session stays intact. */
int cast_set_display_size(int width, int height);
void cast_get_display_sizes(int *requested_width, int *requested_height,
                            int *offered_width, int *offered_height);

/* Echo back the DNS-SD TXT records so ArkTS can publish them via @ohos.net.mdns. */
const char *cast_get_raop_txt(int *len);
const char *cast_get_airplay_txt(int *len);
/* A DNS-SD instance label has at most 63 UTF-8 bytes. The caller owns
 * the snapshot; it remains valid across network changes and receiver stop. */
enum { CAST_SERVICE_NAME_CAPACITY = 64 };
void cast_copy_service_name(char name[CAST_SERVICE_NAME_CAPACITY]);
/* Atomic discovery state and actually published name (empty until ready). */
int cast_get_discovery(char advertised_name[CAST_SERVICE_NAME_CAPACITY]);
int cast_get_http_port(void);

/* Statistics for the UI. */
void cast_get_stats(int *connections, int *video_frames, int *audio_frames,
                    int *width, int *height, int *codec);

#ifdef __cplusplus
}
#endif
#endif
