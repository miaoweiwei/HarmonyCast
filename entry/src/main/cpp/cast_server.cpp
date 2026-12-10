/*
 * cast_server.cpp - UxPlay protocol core driven from ArkTS.
 *
 * HarmonyOS equivalent of UxPlay's uxplay.cpp: owns raop_t + callbacks and keeps
 * the DNS-SD TXT records. Rendering is NOT done here - every H.264/H.265 NAL unit
 * and audio packet goes to ArkTS via napi_glue.cpp, where OH_VideoDecoder draws to
 * an XComponent surface and OHAudio plays the audio.
 *
 * GPLv3: derived from UxPlay (https://github.com/FDH2/UxPlay).
 */

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <fcntl.h>
#include <unistd.h>
#include "uxplay-lib/pin_access.h"
#include <string>

extern "C" {
#include "raop.h"
#include "dnssd.h"
#include "logger.h"
#include "stream.h"
#include "utils.h"
}

#include "cast_bridge.h"
#include "audio_renderer.h"
#include "cast_server.h"
#include "host_ohos.h"
#include "media_snapshot.h"
#include "music_metadata.h"
#include "direct_media.h"
#include "slideshow.h"


struct CastState {
    raop_t *raop = nullptr;
    dnssd_t *dnssd = nullptr;
    bool running = false;
    int open_connections = 0;
    int transport_connections = 0;
    int video_frames = 0;
    int audio_frames = 0;
    int music_sample_rate = 0;
    uint64_t remote_clock_offset = 0;
    int width = 0;
    int height = 0;
    int requested_width = 1920;
    int requested_height = 1080;
    int offered_width = 0;
    int offered_height = 0;
    int codec = 0;
    int http_port = 0;
    std::string pin;
    uint64_t pin_deadline = 0;
    std::string paired_clients_path;
    std::mutex lock;
};

CastState g_state;

/* ---------------------------------------------------------------- logging */

void log_callback(void *cls, int level, const char *msg) {
    (void) cls;
    cast_notify_log(level, msg ? msg : "");
}

/* ------------------------------------------------------------- callbacks */

bool cb_transport_connection(void *, bool opened) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (opened && !g_state.running) return false;
    g_state.transport_connections += opened ? 1 : -1;
    return true;
}

void cb_conn_init(void *cls) {
    (void) cls;
    int count;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        g_state.open_connections++;
        count = g_state.open_connections;
    }
    cast_notify_conn_count(count);
}

void cb_conn_destroy(void *cls) {
    (void) cls;
    int count;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        if (g_state.open_connections > 0) {
            g_state.open_connections--;
        }
        count = g_state.open_connections;
        if (count == 0) {
            g_state.remote_clock_offset = 0;
            g_state.width = g_state.height = g_state.codec = 0;
            g_state.offered_width = g_state.offered_height = 0;
        }
    }
    cast_notify_conn_count(count);
}

void cb_conn_feedback(void *cls) {
    (void) cls;
    /* heartbeat from client: connection still alive */
}

void cb_conn_reset(void *cls, int reason) {
    (void) cls;
    cast_notify_log(LOGGER_INFO, reason == 1 ? "lost connection with client" : "client reset the connection");
    cast_notify_mirror_running(0);
}

void cb_video_reset(void *cls, reset_type_t reset_type) {
    (void) cls;
    (void) reset_type;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        g_state.remote_clock_offset = 0;
        g_state.video_frames = 0;
        g_state.audio_frames = 0;
        g_state.width = g_state.height = g_state.codec = 0;
    }
    cast_notify_video_flush();
    cast_notify_mirror_running(0);
}

int cb_video_set_codec_and_size(void *cls, video_codec_t codec, unsigned short width_source,
                                unsigned short height_source, unsigned short x_offset,
                                unsigned short y_offset, unsigned short width, unsigned short height) {
    (void) cls;
    cast_video_info_t info;
    info.is_h265 = (codec == VIDEO_CODEC_H265) ? 1 : 0;
    info.width_source = (int) width_source;
    info.height_source = (int) height_source;
    info.x_offset = (int) x_offset;
    info.y_offset = (int) y_offset;
    info.width = (int) width;
    info.height = (int) height;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        g_state.music_sample_rate = 0;
        g_state.width = (int) width;
        g_state.height = (int) height;
        g_state.codec = (codec == VIDEO_CODEC_H265) ? 2 : 1;
        g_state.video_frames = 0;
    }
    direct_media_reset();
    media_clear_music();
    cast_notify_video_info(&info);
    cast_notify_mirror_running(1);
    return 0;
}

void cb_video_process(void *cls, raop_ntp_t *ntp, video_decode_struct *data) {
    (void) cls;
    (void) ntp;
    if (!data || !data->data || data->data_len <= 0) {
        return;
    }
    uint64_t pts_ns;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        if (g_state.remote_clock_offset == 0) {
            uint64_t local = data->ntp_time_local ? data->ntp_time_local : get_local_time();
            g_state.remote_clock_offset = local - data->ntp_time_remote;
        }
        pts_ns = data->ntp_time_remote + g_state.remote_clock_offset;
        g_state.video_frames++;
    }
    cast_notify_video_frame(data->data, data->data_len, data->is_h265 ? 1 : 0, pts_ns);
}

void cb_video_pause(void *cls) {
    (void) cls;
    cast_notify_video_pause();
}

void cb_video_resume(void *cls) {
    (void) cls;
    cast_notify_video_resume();
}

void cb_video_flush(void *cls) {
    (void) cls;
    cast_notify_video_flush();
}

void cb_audio_process(void *cls, raop_ntp_t *ntp, audio_decode_struct *data) {
    (void) cls;
    (void) ntp;
    if (!data || !data->data || data->data_len <= 0) {
        return;
    }
    uint64_t pts_ns;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        if (g_state.remote_clock_offset == 0) {
            uint64_t local = data->ntp_time_local ? data->ntp_time_local : get_local_time();
            g_state.remote_clock_offset = local - data->ntp_time_remote;
        }
        pts_ns = data->ntp_time_remote + g_state.remote_clock_offset;
        g_state.audio_frames++;
    }
    {
        static int pkt_log = 0;
        if ((pkt_log++ % 100) == 0) {
            char buf[160];
            snprintf(buf, sizeof(buf), "audio pkt=%d ct=%d len=%d", pkt_log, (int) data->ct, data->data_len);
            cast_notify_log(LOGGER_INFO, buf);
        }
    }
    cast_notify_audio_frame(data->data, data->data_len, (int) data->ct, pts_ns);
}

void cb_audio_flush(void *cls) {
    (void) cls;
    cast_notify_audio_flush();
}

void cb_audio_get_format(void *cls, unsigned char *ct, unsigned short *spf, bool using_screen,
                         unsigned int sample_rate, unsigned int channels) {
    (void) cls;
    cast_audio_format_t fmt;
    fmt.ct = ct ? (int) *ct : 0;
    fmt.spf = spf ? (int) *spf : 0;
    fmt.sample_rate = static_cast<int>(sample_rate);
    fmt.channels = static_cast<int>(channels);
    if (!using_screen) direct_media_reset();
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        g_state.music_sample_rate = using_screen ? 0 : fmt.sample_rate;
        if (!using_screen) media_set_audio_active(true);
    }
    cast_notify_log(LOGGER_INFO, using_screen ? "client audio: screen mirroring" : "client audio: media stream");
    cast_notify_audio_format(&fmt);
}

void cb_audio_set_volume(void *cls, float volume) {
    (void) cls;
    cast_notify_audio_volume((double) volume);
}

double cb_audio_set_client_volume(void *cls) {
    (void) cls;
    return audio_renderer_get_volume_db();
}

void cb_audio_set_metadata(void *cls, const void *buffer, int buflen) {
    (void) cls;
    music::Tags tags;
    if (buflen <= 0 || !music::parse(buffer, static_cast<size_t>(buflen), tags)) return;
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (g_state.music_sample_rate)
        media_set_music_text(std::move(tags.title), std::move(tags.artist), std::move(tags.album),
                            tags.track_id, tags.text_fields);
}

void cb_audio_set_coverart(void *cls, const void *buffer, int buflen) {
    (void) cls;
    if (buflen < 0 || buflen > FLOWCAST_COVER_LIMIT) return;
    auto image = buflen ? media_image(buffer, static_cast<size_t>(buflen)) : nullptr;
    if (buflen && !image) return;
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (g_state.music_sample_rate) media_set_cover(std::move(image));
}

void cb_audio_stop_coverart_rendering(void *cls) {
    (void) cls;
    std::lock_guard<std::mutex> guard(g_state.lock);
    g_state.music_sample_rate = 0;
    media_clear_music();
}

void cb_audio_set_progress(void *cls, uint32_t *start, uint32_t *curr, uint32_t *end) {
    (void) cls;
    if (!start || !curr || !end) return;
    std::lock_guard<std::mutex> guard(g_state.lock);
    const int rate = g_state.music_sample_rate;
    const uint32_t duration = *end - *start;
    if (!rate || duration > INT32_MAX) return;
    // RTP sample counters wrap. A position just before the start means pre-roll.
    const uint32_t delta = *curr - *start;
    const uint32_t position = delta > INT32_MAX ? 0 : std::min(delta, duration);
    media_set_progress(int64_t(position) * 1000 / rate, int64_t(duration) * 1000 / rate);
}

void cb_audio_remote_control_id(void *cls, const char *dacp_id, const char *active_remote_header) {
    (void) cls;
    (void) dacp_id;
    (void) active_remote_header;
}

void cb_mirror_video_running(void *cls, bool is_running) {
    (void) cls;
    cast_notify_mirror_running(is_running ? 1 : 0);
}

void cb_report_client_request(void *cls, char *deviceid, char *model, char *name, bool *admit) {
    (void) cls;
    if (admit) {
        *admit = true;
    }
    cast_notify_client(name ? name : "", model ? model : "", deviceid ? deviceid : "");
}

void cb_display_pin(void *cls, char *pin) {
    (void) cls;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        if (!g_state.running) return;
        g_state.pin = pin ? pin : "";
        g_state.pin_deadline = pin_monotonic_seconds() + PIN_LIFETIME_SECONDS;
    }
    cast_notify_pin(pin ? pin : "");
}

// Only SRP-authenticated 32-byte Ed25519 public keys reach this registry.
std::string paired_clients_path(const char *keyfile) {
    return std::string(keyfile) + ".pin.clients";
}

bool registered_key(FILE *file, const char *key) {
    char line[64];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strcmp(line, key) == 0) return true;
    }
    return false;
}

bool cb_register_client(void *, const char *key) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (!key || strlen(key) != 44 || g_state.paired_clients_path.empty()) return false;
    int fd = open(g_state.paired_clients_path.c_str(), O_CREAT | O_RDWR | O_APPEND, 0600);
    if (fd < 0) return false;
    FILE *file = fdopen(fd, "a+");
    if (!file) {
        close(fd);
        return false;
    }
    rewind(file);
    // A leading newline separates this record even after an interrupted append.
    bool saved = registered_key(file, key) ||
                 (fseek(file, 0, SEEK_END) == 0 && fprintf(file, "\n%s\n", key) == 46 &&
                  fflush(file) == 0 && fsync(fd) == 0);
    return fclose(file) == 0 && saved;
}

bool cb_check_register(void *, const char *key) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (!key || strlen(key) != 44 || g_state.paired_clients_path.empty()) return false;
    FILE *file = fopen(g_state.paired_clients_path.c_str(), "r");
    if (!file) return false;
    bool found = registered_key(file, key);
    fclose(file);
    return found;
}

void cb_export_dacp(void *cls, const char *active_remote, const char *dacp_id) {
    (void) cls;
    (void) active_remote;
    (void) dacp_id;
}

void cb_get_display_size(void *cls, unsigned short *width, unsigned short *height) {
    (void) cls;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        *width = (unsigned short) g_state.requested_width;
        *height = (unsigned short) g_state.requested_height;
        g_state.offered_width = *width;
        g_state.offered_height = *height;
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "display handshake request %ux%u",
             (unsigned int) *width, (unsigned int) *height);
    cast_notify_log(LOGGER_INFO, msg);
}

void cb_get_custom_profile(void *cls, const char **custom_profile) {
    (void) cls;
    if (custom_profile) {
        *custom_profile = nullptr;
    }
}

void cb_on_video_play(void *cls, const char *location, const float start_position) {
    (void) cls;
    (void) location;
    (void) start_position;
}

void cb_on_video_scrub(void *cls, const float position) {
    (void) cls;
    (void) position;
}

void cb_on_video_rate(void *cls, const float rate) {
    (void) cls;
    (void) rate;
}

void cb_on_video_stop(void *cls) {
    (void) cls;
}

void cb_on_video_acquire_playback_info(void *cls, playback_info_t *playback_video) {
    (void) cls;
    (void) playback_video;
}

float cb_on_video_playlist_remove(void *cls) {
    (void) cls;
    return 0.0f;
}

void install_callbacks(raop_callbacks_t *cbs) {
    memset(cbs, 0, sizeof(*cbs));
    cbs->direct_media = direct_media_request;
    cbs->direct_poll = direct_media_poll_reverse;
    cbs->direct_reply = direct_media_reverse_reply;
    cbs->direct_disconnected = direct_media_disconnected;
    cbs->audio_process = cb_audio_process;
    cbs->video_process = cb_video_process;
    cbs->video_pause = cb_video_pause;
    cbs->video_resume = cb_video_resume;
    cbs->conn_feedback = cb_conn_feedback;
    cbs->conn_reset = cb_conn_reset;
    cbs->video_reset = cb_video_reset;
    cbs->video_set_codec_and_size = cb_video_set_codec_and_size;
    cbs->conn_init = cb_conn_init;
    cbs->conn_destroy = cb_conn_destroy;
    cbs->transport_connection = cb_transport_connection;
    cbs->audio_flush = cb_audio_flush;
    cbs->video_flush = cb_video_flush;
    cbs->audio_set_client_volume = cb_audio_set_client_volume;
    cbs->audio_set_volume = cb_audio_set_volume;
    cbs->audio_set_metadata = cb_audio_set_metadata;
    cbs->audio_set_coverart = cb_audio_set_coverart;
    cbs->audio_stop_coverart_rendering = cb_audio_stop_coverart_rendering;
    cbs->audio_remote_control_id = cb_audio_remote_control_id;
    cbs->audio_set_progress = cb_audio_set_progress;
    cbs->audio_get_format = cb_audio_get_format;
    cbs->mirror_video_running = cb_mirror_video_running;
    cbs->report_client_request = cb_report_client_request;
    cbs->display_pin = cb_display_pin;
    cbs->register_client = cb_register_client;
    cbs->check_register = cb_check_register;
    cbs->export_dacp = cb_export_dacp;
    cbs->on_video_play = cb_on_video_play;
    cbs->on_video_scrub = cb_on_video_scrub;
    cbs->on_video_rate = cb_on_video_rate;
    cbs->on_video_stop = cb_on_video_stop;
    cbs->on_video_acquire_playback_info = cb_on_video_acquire_playback_info;
    cbs->on_video_playlist_remove = cb_on_video_playlist_remove;
    cbs->get_custom_profile = cb_get_custom_profile;
    cbs->get_display_size = cb_get_display_size;
}

/* ------------------------------------------------------------ public API */

// Caller holds g_state.lock. A sender can change sockets while the user enters the PIN.
static bool pairing_or_transport_busy() {
    return g_state.transport_connections != 0 || media_presenting() || slideshow_active() ||
           (!g_state.pin.empty() && pin_monotonic_seconds() < g_state.pin_deadline);
}

extern "C" int cast_is_idle_for_restart(void) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    return g_state.running && !pairing_or_transport_busy();
}

extern "C" int cast_clear_paired_devices(const char *keyfile) {
    if (!keyfile || !*keyfile) return 0;
    std::lock_guard<std::mutex> guard(g_state.lock);
    // Pairing can be halfway through verifying a sender before the UI counts it.
    if (pairing_or_transport_busy()) return 0;
    const std::string path = paired_clients_path(keyfile);
    const auto slash = path.rfind('/');
    const std::string directory = slash == std::string::npos ? "." : path.substr(0, slash + 1);
    const char *filename = slash == std::string::npos ? path.c_str() : path.c_str() + slash + 1;
    const int dir_fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd < 0) return 0;
    const bool empty = unlinkat(dir_fd, filename, 0) == 0 || errno == ENOENT;
    const bool saved = empty && fsync(dir_fd) == 0;
    return close(dir_fd) == 0 && saved;
}

extern "C" int cast_set_display_size(int width, int height) {
    if (width < 1 || height < 1 || width > 65535 || height > 65535) return -1;
    std::lock_guard<std::mutex> guard(g_state.lock);
    g_state.requested_width = width;
    g_state.requested_height = height;
    return 0;
}

extern "C" void cast_get_display_sizes(int *requested_width, int *requested_height,
                                       int *offered_width, int *offered_height) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (requested_width) *requested_width = g_state.requested_width;
    if (requested_height) *requested_height = g_state.requested_height;
    if (offered_width) *offered_width = g_state.offered_width;
    if (offered_height) *offered_height = g_state.offered_height;
}

namespace {
extern "C" int cast_start(const cast_config_t *config) {
    if (!config) {
        return -1;
    }
    if (g_state.running) {
        return 0;
    }

    // Apple remembers the receiver public key. Keep PIN-mode trust independent
    // of transient/open-mode pairing when the user switches access policy.
    std::string pin_keyfile;
    const char *keyfile = config->keyfile && *config->keyfile ? config->keyfile : nullptr;
    if (config->pin < ACCESS_OPEN || config->pin > ACCESS_SESSION_CODE) return -1;
    if (config->pin == ACCESS_PAIRED) {
        if (!keyfile) return -1;
        pin_keyfile = std::string(keyfile) + ".pin";
        keyfile = pin_keyfile.c_str();
    }
    if (cast_set_display_size(config->width > 0 ? config->width : 1920,
                              config->height > 0 ? config->height : 1080) != 0) return -1;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        g_state.paired_clients_path = pin_keyfile.empty() ? "" : paired_clients_path(config->keyfile);
        g_state.pin.clear();
        g_state.offered_width = g_state.offered_height = 0;
    }

    /* remember our identity for DNS-SD */
    const char *requested_name = (config->name && *config->name) ? config->name : HOST_DEFAULT_NAME;
    if (config->mac) {
        host_parse_mac_address(config->mac);
    }
    int mac_len = 0;
    const unsigned char *mac = host_get_mac_address(&mac_len);
    char mac_str[32];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac_len > 0 ? mac[0] : 0, mac_len > 1 ? mac[1] : 0, mac_len > 2 ? mac[2] : 0,
             mac_len > 3 ? mac[3] : 0, mac_len > 4 ? mac[4] : 0, mac_len > 5 ? mac[5] : 0);
    host_set_name(requested_name);
    if (config->keyfile && *config->keyfile) {
        host_set_pem_path(config->keyfile);
    }

    raop_callbacks_t cbs;
    install_callbacks(&cbs);
    cbs.cls = (void *) &g_state;

    raop_t *raop = raop_init(&cbs);
    if (!raop) {
        cast_notify_log(LOGGER_ERR, "raop_init failed (network init or missing callbacks)");
        return -2;
    }
    raop_set_log_callback(raop, log_callback, nullptr);
    raop_set_log_level(raop, config->log_level > 0 ? config->log_level : LOGGER_INFO);

    /* nohold = 1: a new client may take over the display from an old one */
    if (raop_init2(raop, 1, mac_str, keyfile) != 0) {
        cast_notify_log(LOGGER_ERR, "raop_init2 failed (pairing key / http daemon)");
        raop_destroy(raop);
        return -3;
    }

    if (config->width > 0) {
        raop_set_plist(raop, "width", config->width);
    }
    if (config->height > 0) {
        raop_set_plist(raop, "height", config->height);
    }
    if (config->refresh_rate > 0) {
        raop_set_plist(raop, "refreshRate", config->refresh_rate);
    }
    if (config->max_fps > 0) {
        raop_set_plist(raop, "maxFPS", config->max_fps);
    }
    raop_set_plist(raop, "overscanned", config->overscanned ? 1 : 0);
    audio_renderer_set_enabled(config->audio_enabled);
    if (config->pin == ACCESS_PAIRED) raop_set_plist(raop, "pin", 1);
    if (config->pin == ACCESS_SESSION_CODE) raop_set_plist(raop, "sessionPassword", 1);

    unsigned short tcp[2] = { 0, 0 };
    unsigned short udp[3] = { 0, 0, 0 };
    tcp[0] = (unsigned short) (config->tcp_ports[0] > 0 ? config->tcp_ports[0] : 0);
    tcp[1] = (unsigned short) (config->tcp_ports[1] > 0 ? config->tcp_ports[1] : 0);
    udp[0] = (unsigned short) (config->udp_ports[0] > 0 ? config->udp_ports[0] : 0);
    udp[1] = (unsigned short) (config->udp_ports[1] > 0 ? config->udp_ports[1] : 0);
    udp[2] = (unsigned short) (config->udp_ports[2] > 0 ? config->udp_ports[2] : 0);
    raop_set_tcp_ports(raop, tcp);
    raop_set_udp_ports(raop, udp);

    /* UxPlay 1.74 semantics: 0 means "any free port". raop_set_tcp_ports() already
       dropped config->tcp_ports[1] into raop->port, so read it back and let the
       http daemon bind; the real port is returned through raop_port. */
    unsigned short raop_port = raop_get_port(raop);
    int started = raop_start_httpd(raop, &raop_port);
    if (started <= 0) {
        cast_notify_log(LOGGER_ERR, "raop_start_httpd failed - port in use?");
        raop_destroy(raop);
        return -4;
    }
    raop_set_port(raop, raop_port);
    g_state.http_port = (int) raop_port;

    /* Publish DNS-SD records with the native responder on both SDK generations. */
    int dnssd_error = 0;
    dnssd_t *dnssd = dnssd_init(requested_name, (int) strlen(requested_name),
                                (const char *) host_get_mac_address(&mac_len), mac_len,
                                (unsigned char) (config->pin == ACCESS_SESSION_CODE ? 3 : config->pin), &dnssd_error);
    if (!dnssd) {
        cast_notify_log(LOGGER_ERR, "dnssd_init failed");
        raop_stop_httpd(raop);
        raop_destroy(raop);
        return -5;
    }
    raop_set_dnssd(raop, dnssd);

    /* same feature bits UxPlay sets in uxplay.cpp:start_dnssd() */
    dnssd_set_airplay_features(dnssd, 0, 1);   /* classic sender-hosted HTTP(S) video */
    dnssd_set_airplay_features(dnssd, 1, 1);   /* photo */
    dnssd_set_airplay_features(dnssd, 2, 0);   /* no protected movie playback */
    dnssd_set_airplay_features(dnssd, 3, 0);   /* no video volume control */
    dnssd_set_airplay_features(dnssd, 4, 0);   /* no HLS */
    dnssd_set_airplay_features(dnssd, 5, 1);   /* Classic timed slides with reverse-channel image fetch */
    dnssd_set_airplay_features(dnssd, 7, 1);   /* screen mirroring */
    dnssd_set_airplay_features(dnssd, 8, 0);   /* no screen rotation */
    dnssd_set_airplay_features(dnssd, 9, 1);   /* audio */
    dnssd_set_airplay_features(dnssd, 11, 1);  /* audio packet redundancy */
    dnssd_set_airplay_features(dnssd, 12, 1);  /* FairPlay secure auth */
    dnssd_set_airplay_features(dnssd, 13, 1);  /* photo preloading */
    dnssd_set_airplay_features(dnssd, 14, 1);  /* FairPlay authentication */
    dnssd_set_airplay_features(dnssd, 15, 1);  /* metadata: artwork */
    dnssd_set_airplay_features(dnssd, 16, 1);  /* metadata: progress */
    dnssd_set_airplay_features(dnssd, 17, 1);  /* metadata: text */
    dnssd_set_airplay_features(dnssd, 18, 1);  /* audio format 1 */
    dnssd_set_airplay_features(dnssd, 19, 1);  /* audio format 2 */
    dnssd_set_airplay_features(dnssd, 20, 1);  /* audio format 3 */
    dnssd_set_airplay_features(dnssd, 21, 1);  /* audio format 4 */
    dnssd_set_airplay_features(dnssd, 22, 1);  /* auth type 4: FairPlay */
    dnssd_set_airplay_features(dnssd, 23, 0);  /* no RSA auth */
    dnssd_set_airplay_features(dnssd, 26, 0);  /* no unified advertiser */
    dnssd_set_airplay_features(dnssd, 27, config->pin != ACCESS_SESSION_CODE);  /* legacy pairing */
    dnssd_set_airplay_features(dnssd, 28, 1);
    dnssd_set_airplay_features(dnssd, 30, 1);  /* RAOP support */
    dnssd_set_airplay_features(dnssd, 42, config->h265 ? 1 : 0);   /* screen multi-codec (HEVC) */

    if (dnssd_register_raop(dnssd, raop_port) != 0 ||
        dnssd_register_airplay(dnssd, raop_port) != 0) {
        cast_notify_log(LOGGER_ERR, "could not advertise the AirPlay service");
        dnssd_unregister_raop(dnssd);
        dnssd_unregister_airplay(dnssd);
        raop_stop_httpd(raop);
        raop_destroy(raop);
        dnssd_destroy(dnssd);
        return -6;
    }
    char service_name[CAST_SERVICE_NAME_CAPACITY];
    snprintf(service_name, sizeof(service_name), "%s", dnssd_get_name(dnssd, nullptr));
    host_set_name(service_name);

    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        g_state.raop = raop;
        g_state.dnssd = dnssd;
        g_state.running = true;
        g_state.video_frames = 0;
        g_state.audio_frames = 0;
        g_state.width = 0;
        g_state.height = 0;
        g_state.codec = 0;
    }

    char msg[256];
    snprintf(msg, sizeof(msg), "listening on TCP port %d as '%s'", (int) raop_port, service_name);
    cast_notify_log(LOGGER_INFO, msg);
    return 0;
}

static int stop_receiver(bool only_if_idle) {
    raop_t *raop = nullptr;
    dnssd_t *dnssd = nullptr;
    {
        std::lock_guard<std::mutex> guard(g_state.lock);
        if (only_if_idle && (!g_state.running || pairing_or_transport_busy())) return 0;
        raop = g_state.raop;
        dnssd = g_state.dnssd;
        g_state.raop = nullptr;
        g_state.dnssd = nullptr;
        g_state.running = false;
        g_state.pin.clear();
        g_state.paired_clients_path.clear();
        g_state.open_connections = 0;
        g_state.width = g_state.height = g_state.codec = 0;
        g_state.offered_width = g_state.offered_height = 0;
    }
    if (raop) {
        raop_stop_httpd(raop);
    }
    if (dnssd) {
        dnssd_unregister_raop(dnssd);
        dnssd_unregister_airplay(dnssd);
        dnssd_destroy(dnssd);
    }
    if (raop) {
        raop_destroy(raop);
    }
    /* Release the OHAudio stream with the session. Leaving it alive across a
       settings-driven stop/start keeps a renderer that the system may have
       interrupted, which plays nothing while video keeps working. */
    audio_renderer_destroy();
    direct_media_reset();
    media_clear();
    cast_notify_mirror_running(0);
    return 1;
}

extern "C" void cast_stop(void) {
    stop_receiver(false);
}

extern "C" int cast_stop_if_idle(void) {
    return stop_receiver(true);
}

extern "C" int cast_copy_pairing_pin(char out[5]) {
    if (!out) return 0;
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (!g_state.running || pin_monotonic_seconds() >= g_state.pin_deadline) g_state.pin.clear();
    snprintf(out, 5, "%s", g_state.pin.c_str());
    return out[0] != 0;
}

extern "C" int cast_is_running(void) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    return g_state.running ? 1 : 0;
}

extern "C" const char *cast_get_raop_txt(int *len) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (!g_state.dnssd) {
        if (len) *len = 0;
        return nullptr;
    }
    return dnssd_get_raop_txt(g_state.dnssd, len);
}

extern "C" const char *cast_get_airplay_txt(int *len) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (!g_state.dnssd) {
        if (len) *len = 0;
        return nullptr;
    }
    return dnssd_get_airplay_txt(g_state.dnssd, len);
}

extern "C" void cast_copy_service_name(char name[CAST_SERVICE_NAME_CAPACITY]) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    const char *claimed = g_state.dnssd ? dnssd_get_name(g_state.dnssd, nullptr) : nullptr;
    snprintf(name, CAST_SERVICE_NAME_CAPACITY, "%s", claimed ? claimed : "");
}

extern "C" int cast_get_http_port(void) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    return g_state.http_port;
}

extern "C" int cast_get_discovery(char advertised_name[CAST_SERVICE_NAME_CAPACITY]) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    const char *name = nullptr;
    int state = dnssd_get_discovery(g_state.dnssd, &name);
    snprintf(advertised_name, CAST_SERVICE_NAME_CAPACITY, "%s", name ? name : "");
    return state;
}

extern "C" void cast_get_stats(int *connections, int *video_frames, int *audio_frames,
                               int *width, int *height, int *codec) {
    std::lock_guard<std::mutex> guard(g_state.lock);
    if (connections) *connections = g_state.open_connections;
    if (video_frames) *video_frames = g_state.video_frames;
    if (audio_frames) *audio_frames = g_state.audio_frames;
    if (width) *width = g_state.width;
    if (height) *height = g_state.height;
    if (codec) *codec = g_state.codec;
}

}  /* namespace */
