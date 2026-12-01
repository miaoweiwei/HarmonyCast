/* Compile the usual RAOP translation unit once, with a fixture for the
 * established audio transport. Pairing and audio decoding have separate tests. */
#include "../entry/src/main/cpp/uxplay-lib/raop.c"

int test_music_snapshot(const char *title, int cover, int position_ms, int duration_ms, bool active);
void test_enable_music_loopback(void);

static void music_request(raop_conn_t *conn, const char *method, const char *type, const void *body, size_t length)
{
    char header[256];
    int n = snprintf(header, sizeof(header), "%s rtsp://127.0.0.1/music RTSP/1.0\r\nCSeq: 1\r\n"
                     "Content-Type: %s\r\nContent-Length: %zu\r\n\r\n", method, type, length);
    assert(n > 0 && (size_t)n < sizeof(header));
    http_request_t *request = http_request_init();
    http_request_add_data(request, header, (size_t)n);
    if (length) http_request_add_data(request, body, length);
    assert(http_request_is_complete(request));

    http_response_t *response = http_response_create();
    http_response_init(response, "RTSP/1.0", 200, "OK");
    char *out = NULL;
    int out_len = 0;
    if (!strcmp(method, "SETUP")) {
        raop_handler_setup(conn, request, response, &out, &out_len);
        plist_t result = NULL;
        plist_from_bin(out, out_len, &result);
        plist_t stream = plist_array_get_item(plist_dict_get_item(result, "streams"), 0);
        uint64_t port = 0;
        plist_get_uint_val(plist_dict_get_item(stream, "dataPort"), &port);
        assert(port > 0 && port <= UINT16_MAX);
        plist_free(result);
    } else if (!strcmp(method, "TEARDOWN")) {
        raop_handler_teardown(conn, request, response, &out, &out_len);
    } else {
        raop_handler_set_parameter(conn, request, response, &out, &out_len);
    }
    free(out);
    http_response_destroy(response);
    http_request_destroy(request);
}

static void stream_request(raop_conn_t *conn, const char *method)
{
    plist_t payload = plist_new_dict();
    plist_t streams = plist_new_array();
    plist_t stream = plist_new_dict();
    plist_dict_set_item(stream, "type", plist_new_uint(96));
    if (!strcmp(method, "SETUP")) {
        plist_dict_set_item(stream, "ct", plist_new_uint(4));
        plist_dict_set_item(stream, "spf", plist_new_uint(1024));
        plist_dict_set_item(stream, "audioFormat", plist_new_uint(1u << 23)); /* 48 kHz AAC-LC */
        plist_dict_set_item(stream, "usingScreen", plist_new_bool(0));
    }
    plist_array_append_item(streams, stream);
    plist_dict_set_item(payload, "streams", streams);
    char *binary = NULL;
    uint32_t length = 0;
    plist_to_bin(payload, &binary, &length);
    assert(binary && length);
    music_request(conn, method, "application/x-apple-binary-plist", binary, length);
    free(binary);
    plist_free(payload);
}

static void wait_music_snapshot(const char *title, int cover, int position, int duration, bool active)
{
    for (int i = 0; i < 200; ++i) {
        if (test_music_snapshot(title, cover, position, duration, active)) return;
        usleep(10000);
    }
    assert(test_music_snapshot(title, cover, position, duration, active));
}

static void music_log(void *unused, int level, const char *message)
{
    (void)unused;
    if (level <= LOGGER_ERR) fprintf(stderr, "%s\n", message);
}

void test_music_transport(raop_callbacks_t *callbacks)
{
    test_enable_music_loopback();
    raop_t server = {0};
    server.logger = logger_init();
    logger_set_callback(server.logger, music_log, NULL);
    server.callbacks = *callbacks;
    raop_conn_t conn = {0};
    conn.raop = &server;
    const unsigned char key[16] = {0}, iv[16] = {0};
    conn.raop_rtp = raop_rtp_init(server.logger, callbacks, NULL, "127.0.0.1", 4, key, iv);
    assert(conn.raop_rtp);
    stream_request(&conn, "SETUP");
    assert(raop_rtp_is_running(conn.raop_rtp));

    const char track[] = "mlit\x00\x00\x00\x0c" "minm\x00\x00\x00\x04" "Song";
    const char progress[] = "progress: 0/48000/96000\r\n";
    const unsigned char png[] = {
        137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,8,2,0,0,0,
        144,119,83,222,0,0,0,12,73,68,65,84,120,156,99,248,207,192,0,0,3,1,1,0,
        201,254,146,239,0,0,0,0,73,69,78,68,174,66,96,130
    };
    music_request(&conn, "SET_PARAMETER", "application/x-dmap-tagged", track, sizeof(track) - 1);
    music_request(&conn, "SET_PARAMETER", "text/parameters", progress, sizeof(progress) - 1);
    music_request(&conn, "SET_PARAMETER", "image/png", png, sizeof(png));
    wait_music_snapshot("Song", 1, 1000, 2000, true);
    music_request(&conn, "SET_PARAMETER", "image/none", NULL, 0);
    wait_music_snapshot("Song", 0, 1000, 2000, true);
    stream_request(&conn, "TEARDOWN");
    wait_music_snapshot("", 0, 0, 0, false);

    raop_rtp_destroy(conn.raop_rtp);
    logger_destroy(server.logger);
    puts("PASS RTSP music SETUP, metadata, PNG/clear, 48 kHz progress and TEARDOWN through the RTP worker");
}
