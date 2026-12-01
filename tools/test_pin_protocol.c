// In-memory exchanges with FlowCast's actual RTSP pairing handlers and crypto.
// The SRP sender is the vendored client implementation, enabled only in this test.
#include "../entry/src/main/cpp/uxplay-lib/raop.c"
#include "srp.h"

static char shown_pin[5];
static char registered[45];
static void display(void *ctx, char *digits) { snprintf(shown_pin, sizeof(shown_pin), "%s", digits); }
static bool remember(void *ctx, const char *key) {
    assert(strlen(key) == 44);
    strcpy(registered, key);
    return true;
}
static bool known(void *ctx, const char *key) { return registered[0] && !strcmp(key, registered); }

static char *post(raop_conn_t *conn, raop_handler_t handler, const char *path, const char *type,
                  const void *body, int len, int expected, int *outlen) {
    http_request_t *request = http_request_init();
    char header[256];
    int n = snprintf(header, sizeof(header), "POST %s RTSP/1.0\r\nCSeq: 1\r\n"
                     "Content-Type: %s\r\nContent-Length: %d\r\n\r\n", path, type, len);
    http_request_add_data(request, header, n);
    if (len) http_request_add_data(request, body, len);
    assert(http_request_is_complete(request));
    char *reply = NULL;
    http_response_t *response = http_response_create();
    http_response_init(response, "RTSP/1.0", 200, "OK");
    handler(conn, request, response, &reply, outlen);
    http_response_finish(response, reply, *outlen);
    const char *wire = http_response_get_data(response, &n);
    assert(n > 12 && atoi(wire + 9) == expected);
    http_request_destroy(request);
    http_response_destroy(response);
    return reply;
}

static plist_t setup(raop_conn_t *conn, plist_t data, int expected) {
    char *body = NULL;
    uint32_t size = 0;
    plist_to_bin(data, &body, &size);
    plist_free(data);
    int outlen = 0;
    char *reply = post(conn, raop_handler_pairsetup_pin, "/pair-setup-pin",
                       "application/x-apple-binary-plist", body, size, expected, &outlen);
    plist_mem_free(body);
    plist_t result = NULL;
    if (outlen) plist_from_bin(reply, outlen, &result);
    free(reply);
    return result;
}

static plist_t begin_pairing(raop_conn_t *conn, const char *user, int status) {
    plist_t params = plist_new_dict();
    plist_dict_set_item(params, "user", plist_new_string(user));
    plist_dict_set_item(params, "method", plist_new_string("pin"));
    return setup(conn, params, status);
}

static void rejected_pin(raop_conn_t *conn, const char *user) {
    plist_t reply = begin_pairing(conn, user, 200);
    uint64_t len_s, len_B;
    const char *salt = plist_get_data_ptr(plist_dict_get_item(reply, "salt"), &len_s);
    const char *B = plist_get_data_ptr(plist_dict_get_item(reply, "pk"), &len_B);
    const char *wrong = !strcmp(shown_pin, "0000") ? "0001" : "0000";
    struct SRPUser *sender = srp_user_new(SRP_SHA, SRP_NG, user, (const unsigned char *)wrong, 4, NULL, NULL, 1);
    const unsigned char *A, *proof;
    int len_A, len_proof;
    srp_user_start_authentication(sender, &user, &A, &len_A);
    srp_user_process_challenge(sender, (const unsigned char *)salt, len_s, (const unsigned char *)B,
                               len_B, &proof, &len_proof);
    plist_free(reply);
    plist_t params = plist_new_dict();
    plist_dict_set_item(params, "pk", plist_new_data((const char *)A, len_A));
    plist_dict_set_item(params, "proof", plist_new_data((const char *)proof, len_proof));
    assert(!setup(conn, params, 470));
    assert(!shown_pin[0] && !registered[0] && !conn->pin_verified);
    srp_user_delete(sender);
}

static void derive(const char *label, const unsigned char *key, int len, unsigned char out[16]) {
    unsigned char hash[64];
    sha_ctx_t *ctx = sha_init();
    sha_update(ctx, (const unsigned char *)label, strlen(label));
    sha_update(ctx, key, len);
    sha_final(ctx, hash, NULL);
    sha_destroy(ctx);
    memcpy(out, hash, 16);
}

static void verify(raop_conn_t *conn, ed25519_key_t *client, ed25519_key_t *signer, bool valid_signature) {
    x25519_key_t *exchange = x25519_key_generate();
    unsigned char keys[68] = {1};
    x25519_key_get_raw(keys + 4, exchange);
    ed25519_key_get_raw(keys + 36, client);
    int n = 0;
    char *reply = post(conn, raop_handler_pairverify, "/pair-verify", "application/octet-stream",
                       keys, sizeof(keys), 200, &n);
    assert(n == 96 && !conn->pin_verified);
    unsigned char secret[32], key[16], iv[16], message[64], signature[68] = {0};
    x25519_key_t *server = x25519_key_from_raw((const unsigned char *)reply);
    assert(x25519_derive_secret(secret, exchange, server));
    derive("Pair-Verify-AES-Key", secret, sizeof(secret), key);
    derive("Pair-Verify-AES-IV", secret, sizeof(secret), iv);
    aes_ctx_t *cipher = aes_ctr_init(key, iv);
    aes_ctr_decrypt(cipher, (unsigned char *)reply + 32, message, sizeof(message));
    memcpy(message, keys + 4, 32);
    memcpy(message + 32, reply, 32);
    ed25519_sign(signature + 4, 64, message, sizeof(message), signer);
    aes_ctr_encrypt(cipher, signature + 4, signature + 4, 64);
    free(reply);
    n = 0;
    free(post(conn, raop_handler_pairverify, "/pair-verify", "application/octet-stream",
              signature, sizeof(signature), valid_signature ? 200 : 470, &n));
    assert(conn->pin_verified == valid_signature);
    aes_ctr_destroy(cipher);
    x25519_key_destroy(server);
    x25519_key_destroy(exchange);
}

static const char digest_uri[] = "rtsp://127.0.0.1/room";

static void digest_setup(raop_conn_t *conn, const char *authorization, int expected) {
    char header[1024];
    int size = snprintf(header, sizeof(header), "SETUP %s RTSP/1.0\r\nCSeq: 4\r\n%s%s%s"
                        "Content-Length: 0\r\n\r\n", digest_uri, authorization ? "Authorization: " : "",
                        authorization ? authorization : "", authorization ? "\r\n" : "");
    http_request_t *request = http_request_init();
    http_request_add_data(request, header, size);
    assert(http_request_is_complete(request));
    http_response_t *response = http_response_create();
    http_response_init(response, "RTSP/1.0", 200, "OK");
    assert(authorize_session_code(conn, request, response) == (expected == 200));
    http_response_finish(response, NULL, 0);
    const char *data = http_response_get_data(response, &size);
    assert(size > 12 && atoi(data + 9) == expected);
    if (expected == 401) {
        char challenge[100];
        snprintf(challenge, sizeof(challenge), "WWW-Authenticate: Digest realm=\"raop\", nonce=\"%s\"", conn->raop->nonce);
        assert(strlen(conn->raop->nonce) == 32 && strstr(data, challenge));
    }
    http_request_destroy(request);
    http_response_destroy(response);
}

static void make_sender_digest(char out[512], const char *code, const char *nonce, const char *method, const char *uri) {
    char buffer[256];
    snprintf(buffer, sizeof(buffer), "AirPlay:raop:%s", code);
    char *ha1 = get_md5(buffer);
    snprintf(buffer, sizeof(buffer), "%s:%s", method, uri);
    char *ha2 = get_md5(buffer);
    snprintf(buffer, sizeof(buffer), "%s:%s:%s", ha1, nonce, ha2);
    char *result = get_md5(buffer);
    snprintf(out, 512, "Digest username=\"AirPlay\", realm=\"raop\", nonce=\"%s\", uri=\"%s\", response=\"%s\"",
             nonce, uri, result);
    free(ha1); free(ha2); free(result);
}

static void sender_digest(char out[512], const char *code, const char *nonce) {
    make_sender_digest(out, code, nonce, "SETUP", digest_uri);
}

static void each_connection(void) {
    raop_t receiver = { .pin_mode = ACCESS_SESSION_CODE, .last_session_code = -1 };
    receiver.callbacks.display_pin = display;
    unsigned char addr[4] = {127, 0, 0, 1};
    raop_conn_t initial = { .raop = &receiver, .remote = addr, .remotelen = sizeof(addr) };
    assert(pin_request_access(2, false, "RTSP/1.0", "SETUP", digest_uri, false) == PIN_DIGEST_CHALLENGE);
    digest_setup(&initial, NULL, 401);
    char code[5], authorization[512];
    strcpy(code, shown_pin);
    assert(strlen(code) == 4);
    sender_digest(authorization, code, receiver.nonce);
    raop_conn_t first = initial;
    digest_setup(&first, authorization, 200);
    assert(!initial.authenticated && first.authenticated && !shown_pin[0]);
    assert(pin_request_access(2, first.authenticated, "RTSP/1.0", "SETUP", digest_uri, false) == PIN_AUTHORIZED);
    assert(pin_request_access(2, first.authenticated, "RTSP/1.0", "RECORD", digest_uri, false) == PIN_AUTHORIZED);

    // A returning paired sender and its cached password still face the new challenge.
    raop_conn_t next = initial;
    next.pin_verified = true;
    digest_setup(&next, authorization, 401);
    assert(strcmp(code, shown_pin) && !next.authenticated && first.authenticated);
    sender_digest(authorization, code, receiver.nonce);
    digest_setup(&next, authorization, 401);
    assert(!next.authenticated && first.authenticated);
    unsigned char other_addr[4] = {127, 0, 0, 2};
    raop_conn_t other = { .raop = &receiver, .remote = other_addr, .remotelen = sizeof(other_addr) };
    digest_setup(&other, NULL, 409);
    sender_digest(authorization, shown_pin, receiver.nonce);
    receiver.pin_deadline = pin_monotonic_seconds();
    digest_setup(&next, authorization, 401);
    assert(!next.authenticated && first.authenticated);
    sender_digest(authorization, shown_pin, receiver.nonce);
    digest_setup(&next, authorization, 200);
    assert(next.authenticated && !shown_pin[0]);
    assert(pin_request_access(2, false, "HTTP/1.1", "POST", "/play", true) == PIN_DENIED);
    assert(pin_request_access(2, false, "RTSP/1.0", "TEARDOWN", digest_uri, false) == PIN_DENIED);
    puts("PASS per-connection RTSP Digest: fresh code, native challenge, retry, expiry, takeover isolation and media reuse");
}

// The protocol dispatcher uses the running RTP workers, independently of open
// TCP connections. The host fixtures model their lifecycle without real devices.
static raop_conn_t live_control;
static int audio_running, mirror_running, direct_calls;
void *httpd_get_connection_by_type(httpd_t *httpd, connection_type_t type, int instance) {
    return type == CONNECTION_TYPE_RAOP && instance == 1 ? &live_control : NULL;
}
int raop_rtp_is_running(raop_rtp_t *rtp) { return audio_running; }
int raop_rtp_mirror_is_running(raop_rtp_mirror_t *mirror) { return mirror_running; }
void raop_rtp_stop(raop_rtp_t *rtp) { audio_running = 0; }
void raop_rtp_mirror_stop(raop_rtp_mirror_t *mirror) { mirror_running = 0; }
void raop_rtp_destroy(raop_rtp_t *rtp) { assert(false); }
void raop_rtp_mirror_destroy(raop_rtp_mirror_t *mirror) { assert(false); }
int httpd_set_connection_type(httpd_t *http, void *context, connection_type_t type) {
    (void)http; (void)context; (void)type;
    return 0;
}
int httpd_count_connection_type(httpd_t *http, connection_type_t type) { return 0; }
static void reset_video(void *ctx, reset_type_t reason) { assert(reason == RESET_TYPE_RTP_SHUTDOWN); }
const char *dnssd_get_hw_addr(dnssd_t *dnssd, int *len) { *len = 6; return "ABCDEF"; }
uint64_t dnssd_get_airplay_features(dnssd_t *dnssd) { return 0; }
static int accept_direct(void *socket, const unsigned char *peer, int peer_len, unsigned zone,
                         const unsigned char *key, http_request_t *request, char **body, int *len,
                         const char **type) {
    direct_calls++;
    return 200;
}
static void expect_direct(raop_conn_t *conn, const char *request_line, const char *auth, int expected) {
    char wire[1024];
    int size = snprintf(wire, sizeof(wire), "%s HTTP/1.1\r\nHost: localhost\r\n%s%s%s"
                        "Content-Length: 0\r\n\r\n", request_line, auth ? "Authorization: " : "",
                        auth ? auth : "", auth ? "\r\n" : "");
    http_request_t *request = http_request_init();
    assert(!http_request_add_data(request, wire, size) && http_request_is_complete(request));
    http_response_t *response = NULL;
    assert(direct_http_request(conn, request, &response));
    const char *data = http_response_get_data(response, &size);
    assert(size > 12 && !memcmp(data, "HTTP/1.1 ", 9) && atoi(data + 9) == expected);
    assert(size < sizeof(wire));
    memcpy(wire, data, size);
    wire[size] = 0;
    assert(strstr(wire, "Content-Length: 0\r\n"));
    http_request_destroy(request);
    http_response_destroy(response);
}
static void teardown_both(raop_conn_t *owner) {
    plist_t cmd = plist_new_dict(), streams = plist_new_array();
    for (int i = 0; i < 2; ++i) {
        plist_t stream = plist_new_dict();
        plist_dict_set_item(stream, "type", plist_new_uint(i ? 110 : 96));
        plist_array_append_item(streams, stream);
    }
    plist_dict_set_item(cmd, "streams", streams);
    char *body = NULL;
    uint32_t size = 0;
    plist_to_bin(cmd, &body, &size);
    plist_free(cmd);
    http_request_t *request = http_request_init();
    char hdr[200];
    int hlen = snprintf(hdr, sizeof(hdr), "TEARDOWN /stream RTSP/1.0\r\nCSeq: 2\r\n"
                        "Content-Length: %u\r\n\r\n", size);
    http_request_add_data(request, hdr, hlen);
    http_request_add_data(request, body, size);
    plist_mem_free(body);
    assert(http_request_is_complete(request));
    http_response_t *response = http_response_create();
    http_response_init(response, "RTSP/1.0", 200, "OK");
    char *reply = NULL;
    int reply_size = 0;
    raop_handler_teardown(owner, request, response, &reply, &reply_size);
    http_request_destroy(request);
    http_response_destroy(response);
}
static void media_arbitration(void) {
    raop_t receiver = {0};
    receiver.callbacks.direct_media = accept_direct;
    receiver.callbacks.video_reset = reset_video;
    receiver.logger = logger_init();
    logger_set_level(receiver.logger, LOGGER_EMERG);
    live_control.raop = &receiver;
    receiver.callbacks.display_pin = display;
    unsigned char ip[4] = {127,0,0,1};
    raop_conn_t remote = {.raop=&receiver, .remote=ip, .remotelen=4};
    live_control.raop_rtp = (raop_rtp_t *)&audio_running;
    live_control.raop_rtp_mirror = (raop_rtp_mirror_t *)&mirror_running;
    expect_direct(&remote, "PUT /photo", NULL, 200);
    audio_running = 1;
    expect_direct(&remote, "PUT /photo", NULL, 409);
    mirror_running = 1;
    audio_running = 0;
    expect_direct(&remote, "POST /play", NULL, 409);
    audio_running = 1;
    teardown_both(&live_control);
    assert(!audio_running && !mirror_running);
    expect_direct(&remote, "POST /play", NULL, 200);
    assert(direct_calls == 2);
    receiver.pin_mode = ACCESS_SESSION_CODE;
    expect_direct(&remote, "PUT /photo", NULL, 401);
    // Authentication is bound to this method and path, as it is for RTSP SETUP.
    char fields[512];
    make_sender_digest(fields, shown_pin, receiver.nonce, "PUT", "/photo");
    expect_direct(&remote, "PUT /photo", fields, 200);
    expect_direct(&remote, "PUT /photo", NULL, 200);
    raop_conn_t reconnect = {.raop=&receiver, .remote=ip, .remotelen=4};
    expect_direct(&reconnect, "PUT /photo", NULL, 401);
    logger_destroy(receiver.logger);
    puts("PASS direct HTTP: active RTP excludes photo and URL playback, idle control permits it, Digest on reconnect");
}

int main(void) {
    // Native password-mode senders complete FairPlay before the protected SETUP.
    assert(pin_request_access(2, false, "RTSP/1.0", "POST", "/fp-setup", false) == PIN_PREFLIGHT);
    each_connection();
    media_arbitration();
    const char *user = "10:22:33:44:55:66";
    int result = 0;
    raop_t receiver = { .pin = 1, .pin_mode = ACCESS_PAIRED };
    receiver.logger = logger_init();
    logger_set_level(receiver.logger, LOGGER_EMERG);
    receiver.pairing = pairing_init_generate("test-receiver", NULL, &result);
    receiver.callbacks.display_pin = display;
    receiver.callbacks.check_register = known;
    receiver.callbacks.register_client = remember;
    unsigned char addr[4] = {127, 0, 0, 1};
    raop_conn_t first = { .raop = &receiver, .remote = addr, .remotelen = sizeof(addr) };
    raop_conn_t pairing = first;
    pairing.session = pairing_session_init(receiver.pairing);
    ed25519_key_t *client = ed25519_key_generate(user, NULL, &result);
    int outlen = 0;
    free(post(&first, raop_handler_pairpinstart, "/pair-pin-start", "application/octet-stream",
              NULL, 0, 200, &outlen));
    assert(strlen(shown_pin) == 4 && strspn(shown_pin, "0123456789") == 4);
    rejected_pin(&pairing, user);
    free(post(&first, raop_handler_pairpinstart, "/pair-pin-start", "application/octet-stream",
              NULL, 0, 200, &outlen));
    receiver.pin_deadline = pin_monotonic_seconds();
    assert(!begin_pairing(&pairing, user, 470));
    free(post(&first, raop_handler_pairpinstart, "/pair-pin-start", "application/octet-stream",
              NULL, 0, 200, &outlen));
    unsigned char second_peer[4] = {127, 0, 0, 2};
    raop_conn_t other = first;
    other.remote = second_peer;
    char original[5];
    strcpy(original, shown_pin);
    free(post(&other, raop_handler_pairpinstart, "/pair-pin-start", "application/octet-stream",
              NULL, 0, 409, &outlen));
    assert(!strcmp(original, shown_pin));

    struct SRPUser *sender = srp_user_new(SRP_SHA, SRP_NG, user, (unsigned char *)shown_pin, 4, NULL, NULL, 1);
    const unsigned char *A = NULL, *proof = NULL;
    int len_A = 0, len_proof = 0;
    srp_user_start_authentication(sender, &user, &A, &len_A);
    plist_t reply = begin_pairing(&pairing, user, 200);
    uint64_t len_s, len_B;
    const char *salt = plist_get_data_ptr(plist_dict_get_item(reply, "salt"), &len_s);
    const char *B = plist_get_data_ptr(plist_dict_get_item(reply, "pk"), &len_B);
    srp_user_process_challenge(sender, (unsigned char *)salt, len_s, (unsigned char *)B, len_B,
                               &proof, &len_proof);
    plist_free(reply);
    assert(len_proof == SRP_PROOF_SIZE);
    plist_t params = plist_new_dict();
    plist_dict_set_item(params, "pk", plist_new_data((const char *)A, len_A));
    plist_dict_set_item(params, "proof", plist_new_data((const char *)proof, len_proof));
    reply = setup(&pairing, params, 200);
    const char *confirmation = plist_get_data_ptr(plist_dict_get_item(reply, "proof"), &len_s);
    assert(len_s == SRP_PROOF_SIZE);
    srp_user_verify_session(sender, (unsigned char *)confirmation);
    assert(srp_user_is_authenticated(sender) && !registered[0]);
    plist_free(reply);

    unsigned char key[16], iv[16], public_key[32], encrypted[32], tag[16];
    int len_K;
    const unsigned char *K = srp_user_get_session_key(sender, &len_K);
    derive("Pair-Setup-AES-Key", K, len_K, key);
    derive("Pair-Setup-AES-IV", K, len_K, iv);
    iv[15]++;
    ed25519_key_get_raw(public_key, client);
    assert(gcm_encrypt(public_key, 32, encrypted, key, iv, tag) == 32);
    params = plist_new_dict();
    plist_dict_set_item(params, "epk", plist_new_data((char *)encrypted, 32));
    plist_dict_set_item(params, "authTag", plist_new_data((char *)tag, 16));
    reply = setup(&pairing, params, 200);
    assert(reply && !shown_pin[0] && registered[0] && !pairing.pin_verified);
    plist_free(reply);
    verify(&pairing, client, client, true);
    raop_conn_t returning = first;
    returning.session = pairing_session_init(receiver.pairing);
    verify(&returning, client, client, true);
    raop_conn_t mismatched = first;
    mismatched.session = pairing_session_init(receiver.pairing);
    ed25519_key_t *different = ed25519_key_generate("different-client", NULL, &result);
    verify(&mismatched, client, different, false);
    ed25519_key_destroy(different);
    pairing_session_destroy(mismatched.session);

    assert(pin_request_access(true, false, "RTSP/1.0", "GET", "/info", false) == PIN_PREFLIGHT);
    const char *methods[] = {"SETUP", "RECORD", "FLUSH", "TEARDOWN", "SET_PARAMETER"};
    for (unsigned i = 0; i < sizeof(methods)/sizeof(*methods); ++i) {
        assert(pin_request_access(true, false, "RTSP/1.0", methods[i], "/stream", false) == PIN_DENIED);
        assert(pin_request_access(true, returning.pin_verified, "RTSP/1.0", methods[i], "/stream", false) == PIN_AUTHORIZED);
        assert(pin_request_access(false, false, "RTSP/1.0", methods[i], "/stream", false) == PIN_AUTHORIZED);
    }
    assert(pin_request_access(true, false, "HTTP/1.1", "POST", "/play", true) == PIN_DENIED);
    srp_user_delete(sender);
    ed25519_key_destroy(client);
    pairing_session_destroy(pairing.session);
    pairing_session_destroy(returning.session);
    pairing_destroy(receiver.pairing);
    logger_destroy(receiver.logger);
    puts("PASS native PIN: split-connection SRP, Ed25519 association, signed session and returning sender");
}
