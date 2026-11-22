/**
 *  Copyright (C) 2018  Juho Vähä-Herttua
 *  Copyright (C) 2020  Jaslo Ziska
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *==================================================================
 * modified by fduncanh 2021, 2023
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <stdbool.h>
#include <ctype.h>
#include <strings.h>
#include <openssl/crypto.h>
#include <openssl/sha.h> // for SHA512_DIGEST_LENGTH

#include "pairing.h"
#include "crypto.h"
#include "srp.h"

#define SALT_KEY "Pair-Verify-AES-Key"
#define SALT_IV "Pair-Verify-AES-IV"

typedef struct srp_s {
    bool proof_valid;
    unsigned char salt[SRP_SALT_SIZE];
    unsigned char verifier[SRP_VERIFIER_SIZE];
    unsigned char session_key[SRP_SESSION_KEY_SIZE];
    unsigned char private_key[SRP_PRIVATE_KEY_SIZE];
} srp_t;

struct pairing_s {
    ed25519_key_t *ed;
};

typedef enum {
    STATUS_INITIAL,
    STATUS_SETUP,
    STATUS_HANDSHAKE,
    STATUS_FINISHED
} status_t;

struct pairing_session_s {
    status_t status;

    ed25519_key_t *ed_ours;
    ed25519_key_t *ed_theirs;

    x25519_key_t *ecdh_ours;
    x25519_key_t *ecdh_theirs;
    unsigned char ecdh_secret[X25519_KEY_SIZE];

    char username[SRP_USERNAME_SIZE + 1]; 
    unsigned char client_pk[ED25519_KEY_SIZE];
    bool pair_setup;
  
    /* srp items */
    srp_t *srp;
};

static int
derive_key_internal(pairing_session_t *session, const unsigned char *salt, unsigned int saltlen, unsigned char *key, unsigned int keylen)
{
    unsigned char hash[SHA512_DIGEST_LENGTH] = {0};

    if (keylen > sizeof(hash)) {
        return -1;
    }

    sha_ctx_t *ctx = sha_init();
    sha_update(ctx, salt, saltlen);
    sha_update(ctx, session->ecdh_secret, X25519_KEY_SIZE);
    sha_final(ctx, hash, NULL);
    sha_destroy(ctx);

    memcpy(key, hash, keylen);
    return 0;
}

pairing_t *
pairing_init_generate(const char *device_id, const char *keyfile, int *result)
{
    *result = 0;
    pairing_t *pairing = (pairing_t *) calloc(1, sizeof(pairing_t));
    if (!pairing) {
        return NULL;
    }

    pairing->ed = ed25519_key_generate(device_id, keyfile, result);

    return pairing;
}

void
pairing_get_public_key(pairing_t *pairing, unsigned char public_key[ED25519_KEY_SIZE])
{
    assert(pairing);
    ed25519_key_get_raw(public_key, pairing->ed);
}

int
pairing_get_ecdh_secret_key(pairing_session_t *session, unsigned char ecdh_secret[X25519_KEY_SIZE])
{
    assert(session);
    switch (session->status) {
    case STATUS_INITIAL:
        return 0;
    default:
        memcpy(ecdh_secret, session->ecdh_secret, X25519_KEY_SIZE);
        return 1;
    }
}

pairing_session_t *
pairing_session_init(pairing_t *pairing)
{
    if (!pairing) {
        return NULL;
    }

    pairing_session_t *session = (pairing_session_t *) calloc(1, sizeof(pairing_session_t));
    if (!session) {
        return NULL;
    }

    session->ed_ours = ed25519_key_copy(pairing->ed);

    session->status = STATUS_INITIAL;
    session->srp = NULL;
    session->pair_setup = false;
    return session;
}

void
pairing_session_set_setup_status(pairing_session_t *session)
{
    assert(session);
    session->status = STATUS_SETUP;
}

int
pairing_session_check_handshake_status(pairing_session_t *session)
{
    assert(session);
    switch (session->status) {
    case STATUS_SETUP:
    case STATUS_HANDSHAKE:
        return 0;
    default:
        return -1;
    }
}

int
pairing_session_handshake(pairing_session_t *session, const unsigned char ecdh_key[X25519_KEY_SIZE],
                          const unsigned char ed_key[ED25519_KEY_SIZE])
{
    assert(session);

    if (session->status != STATUS_SETUP || session->ecdh_ours) {
        return -1;
    }

    session->ecdh_theirs = x25519_key_from_raw(ecdh_key);
    session->ed_theirs = ed25519_key_from_raw(ed_key);

    session->ecdh_ours = x25519_key_generate();

    if (!x25519_derive_secret(session->ecdh_secret, session->ecdh_ours, session->ecdh_theirs)) return -1;

    session->status = STATUS_HANDSHAKE;
    return 0;
}

int
pairing_session_get_public_key(pairing_session_t *session, unsigned char ecdh_key[X25519_KEY_SIZE])
{
    assert(session);

    if (session->status != STATUS_HANDSHAKE) {
        return -1;
    }

    x25519_key_get_raw(ecdh_key, session->ecdh_ours);

    return 0;
}



// The challenge advertises RFC 2069 Digest (MD5, no qop), as used by AirPlay.
// Parse bounded fields independently of their order; quoted URIs may contain commas.
typedef struct {
    char *username, *realm, *nonce, *uri, *response, *algorithm;
} digest_fields_t;

static bool parse_digest(char *text, digest_fields_t *fields) {
    if (strncasecmp(text, "Digest ", 7)) return false;
    char *cursor = text + 7;
    while (*cursor) {
        while (*cursor == ' ' || *cursor == '\t') ++cursor;
        char *name = cursor;
        while (isalnum((unsigned char)*cursor) || *cursor == '-' || *cursor == '_') ++cursor;
        char *name_end = cursor;
        while (*cursor == ' ' || *cursor == '\t') ++cursor;
        if (name_end == name || *cursor++ != '=') return false;
        *name_end = 0;
        while (*cursor == ' ' || *cursor == '\t') ++cursor;
        char *value = cursor;
        if (*cursor == '"') {
            value = ++cursor;
            char *out = cursor;
            while (*cursor && *cursor != '"') {
                if (*cursor == '\\' && !*++cursor) return false;
                *out++ = *cursor++;
            }
            if (*cursor++ != '"') return false;
            *out = 0;
        } else {
            while (*cursor && *cursor != ',' && *cursor != ' ' && *cursor != '\t') ++cursor;
        }
        char *end = cursor;
        while (*cursor == ' ' || *cursor == '\t') ++cursor;
        if (*cursor && *cursor++ != ',') return false;
        *end = 0;
        char **slot = NULL;
        if (!strcasecmp(name, "username")) slot = &fields->username;
        else if (!strcasecmp(name, "realm")) slot = &fields->realm;
        else if (!strcasecmp(name, "nonce")) slot = &fields->nonce;
        else if (!strcasecmp(name, "uri")) slot = &fields->uri;
        else if (!strcasecmp(name, "response")) slot = &fields->response;
        else if (!strcasecmp(name, "algorithm")) slot = &fields->algorithm;
        else if (!strcasecmp(name, "qop")) return false; // qop was not offered
        if (slot) {
            if (*slot) return false;
            *slot = value;
        }
    }
    return fields->username && fields->realm && fields->nonce && fields->uri && fields->response;
}

static void digest_hash(const char *first, const char *second, const char *third, char hex[33]) {
    md5_ctx_t *ctx = md5_init();
    const unsigned char colon = ':';
    md5_update(ctx, (const unsigned char *)first, strlen(first));
    md5_update(ctx, &colon, 1);
    md5_update(ctx, (const unsigned char *)second, strlen(second));
    if (third) {
        md5_update(ctx, &colon, 1);
        md5_update(ctx, (const unsigned char *)third, strlen(third));
    }
    unsigned char hash[16];
    md5_final(ctx, hash, NULL);
    md5_destroy(ctx);
    for (size_t i = 0; i < sizeof(hash); ++i) snprintf(hex + i * 2, 3, "%02x", hash[i]);
}

bool pairing_digest_verify(const char *method, const char *uri, const char *authorization,
                           const char *nonce, const char *password) {
    char header[1025]; // matches the RTSP request-header limit
    if (!authorization || strlen(authorization) >= sizeof(header) || !nonce || !*nonce) return false;
    strcpy(header, authorization);
    digest_fields_t fields = {0};
    if (!parse_digest(header, &fields) || strcmp(fields.realm, "raop") ||
        strcmp(fields.uri, uri) || strcmp(fields.nonce, nonce) || strlen(fields.response) != 32 ||
        (fields.algorithm && strcasecmp(fields.algorithm, "MD5"))) return false;
    char h1[33], h2[33], expected[33];
    digest_hash(fields.username, fields.realm, password, h1);
    digest_hash(method, uri, NULL, h2);
    digest_hash(h1, nonce, h2, expected);
    for (int i = 0; i < 32; ++i) fields.response[i] = (char)tolower((unsigned char)fields.response[i]);
    return CRYPTO_memcmp(fields.response, expected, 32) == 0;
}

int
pairing_session_get_signature(pairing_session_t *session, unsigned char signature[PAIRING_SIG_SIZE])
{
    unsigned char sig_msg[PAIRING_SIG_SIZE];
    unsigned char key[AES_128_BLOCK_SIZE];
    unsigned char iv[AES_128_BLOCK_SIZE];
    aes_ctx_t *aes_ctx;

    assert(session);

    if (session->status != STATUS_HANDSHAKE) {
        return -1;
    }

    /* First sign the public ECDH keys of both parties */
    x25519_key_get_raw(sig_msg, session->ecdh_ours);
    x25519_key_get_raw(sig_msg + X25519_KEY_SIZE, session->ecdh_theirs);

    ed25519_sign(signature, PAIRING_SIG_SIZE, sig_msg, PAIRING_SIG_SIZE, session->ed_ours);

    /* Then encrypt the result with keys derived from the shared secret */
    derive_key_internal(session, (const unsigned char *) SALT_KEY, strlen(SALT_KEY), key, sizeof(key));
    derive_key_internal(session, (const unsigned char *) SALT_IV, strlen(SALT_IV), iv, sizeof(iv));

    aes_ctx = aes_ctr_init(key, iv);
    aes_ctr_encrypt(aes_ctx, signature, signature, PAIRING_SIG_SIZE);
    aes_ctr_destroy(aes_ctx);

    return 0;
}

int
pairing_session_finish(pairing_session_t *session, const unsigned char signature[PAIRING_SIG_SIZE])
{
    unsigned char sig_buffer[PAIRING_SIG_SIZE] = {0};
    unsigned char sig_msg[PAIRING_SIG_SIZE] = {0};
    unsigned char key[AES_128_BLOCK_SIZE] = {0};
    unsigned char iv[AES_128_BLOCK_SIZE] = {0};
    aes_ctx_t *aes_ctx;

    assert(session);

    if (session->status != STATUS_HANDSHAKE) {
        return -1;
    }

    /* First decrypt the signature with keys derived from the shared secret */
    derive_key_internal(session, (const unsigned char *) SALT_KEY, strlen(SALT_KEY), key, sizeof(key));
    derive_key_internal(session, (const unsigned char *) SALT_IV, strlen(SALT_IV), iv, sizeof(iv));

    aes_ctx = aes_ctr_init(key, iv);
    /* One fake round for the initial handshake encryption */
    aes_ctr_encrypt(aes_ctx, sig_buffer, sig_buffer, PAIRING_SIG_SIZE);
    aes_ctr_encrypt(aes_ctx, signature, sig_buffer, PAIRING_SIG_SIZE);
    aes_ctr_destroy(aes_ctx);

    /* Then verify the signature with public ECDH keys of both parties */
    x25519_key_get_raw(sig_msg, session->ecdh_theirs);
    x25519_key_get_raw(sig_msg + X25519_KEY_SIZE, session->ecdh_ours);

    if (!ed25519_verify(sig_buffer, PAIRING_SIG_SIZE, sig_msg, PAIRING_SIG_SIZE, session->ed_theirs)) {
        return -2;
    }

    session->status = STATUS_FINISHED;
    return 0;
}

void
pairing_session_destroy(pairing_session_t *session)
{
    if (session) {
        ed25519_key_destroy(session->ed_ours);
        ed25519_key_destroy(session->ed_theirs);

        x25519_key_destroy(session->ecdh_ours);
        x25519_key_destroy(session->ecdh_theirs);
        if (session->srp) {
            free(session->srp);
            session->srp = NULL;
        }
        free(session);
    }
}

void
pairing_destroy(pairing_t *pairing)
{
    if (pairing) {
        ed25519_key_destroy(pairing->ed);
        free(pairing);
    }
}

int
random_pin() {
    uint16_t value;
    // Rejection sampling gives every displayed code the same probability.
    do {
        if (get_random_bytes((unsigned char *)&value, sizeof(value)) != 1) return -1;
    } while (value >= 60000);
    return value % 10000;
}

int
srp_new_user(pairing_session_t *session, pairing_t *pairing, const char *device_id, const char *pin,
             const char **salt, int *len_salt,  char **pk, int *len_pk) {
    if (!device_id || !*device_id || strlen(device_id) > SRP_USERNAME_SIZE) {
        return -1;
    }

    strncpy(session->username, device_id, SRP_USERNAME_SIZE);
    
    if (session->srp) {
        free (session->srp);
        session->srp = NULL;
    }
    session->srp = (srp_t *) calloc(1, sizeof(srp_t));
    if (!session->srp) {
        return -2;
    }

    if (get_random_bytes(session->srp->private_key, SRP_PRIVATE_KEY_SIZE) != 1) return -2;
    
    const unsigned char *srp_b = session->srp->private_key;
    unsigned char * srp_B = NULL;
    unsigned char * srp_s = NULL;
    unsigned char * srp_v = NULL;
    int len_b = SRP_PRIVATE_KEY_SIZE;
    int len_B = 0;
    int len_s = 0;
    int len_v = 0;
    srp_create_salted_verification_key(SRP_SHA, SRP_NG, device_id,
                                       (const unsigned char *) pin, strlen (pin),
                                       (const unsigned char **) &srp_s, &len_s,
                                       (const unsigned char **) &srp_v, &len_v,
                                       NULL, NULL);

    /* srp_create_salted_verification_key does not return leading zeros of srp_s and srp_v */
    int s_offset = SRP_SALT_SIZE - len_s;
    int v_offset = SRP_VERIFIER_SIZE - len_v;
    
    if (!srp_s || !srp_v || len_s <= 0 || len_v <= 0 || s_offset < 0 || v_offset < 0) {
        free(srp_s);
        free(srp_v);
        return -3;
    }

    memcpy(session->srp->salt + s_offset, srp_s, len_s);
    memcpy(session->srp->verifier + v_offset, srp_v, len_v);
    if (s_offset) {
        memset(session->srp->salt, 0, s_offset);
    }
    if (v_offset) {
        memset(session->srp->verifier, 0, v_offset);
    }

    *salt = (char *) session->srp->salt + s_offset;
    *len_salt = len_s;

    srp_create_server_ephemeral_key(SRP_SHA, SRP_NG,
                                    srp_v, len_v,
                                    srp_b, len_b,
                                    (const unsigned char **) &srp_B, &len_B,
                                    NULL, NULL, 1);

    *pk = (char *) srp_B;
    *len_pk = len_B;

    free(srp_s);
    free(srp_v);

    return srp_B && len_B > 0 ? 0 : -3;
}

int
srp_validate_proof(pairing_session_t *session, pairing_t *pairing, const unsigned char *A,
                   int len_A, unsigned char *proof, int proof_len) {
    if (!session->srp || session->srp->proof_valid || !A || len_A <= 0 ||
        len_A > SRP_PK_SIZE || !proof || proof_len != SRP_PROOF_SIZE) return -1;
    int authenticated  = 0;
    const unsigned char *B =  NULL;
    const unsigned char *b = session->srp->private_key;
    int len_b = SRP_PRIVATE_KEY_SIZE;
    int len_B = 0;
    int len_K = 0;
    const unsigned char *session_key  = NULL;
    const unsigned char *M2 = NULL;

    struct SRPVerifier *verifier = srp_verifier_new(SRP_SHA, SRP_NG, (const char *) session->username,
                                                    (const unsigned char *) session->srp->salt, SRP_SALT_SIZE,
                                                    (const unsigned char *) session->srp->verifier, SRP_VERIFIER_SIZE,
                                                    A, len_A,
                                                    b, len_b,
                                                    &B, &len_B, NULL, NULL, 1);

    if (!verifier) return -1;
    srp_verifier_verify_session(verifier, proof, &M2);
    authenticated = srp_verifier_is_authenticated(verifier);
    if (authenticated == 0) {
        /* HTTP 470 should be sent to client if not verified.*/
        srp_verifier_delete(verifier);
        free (session->srp);
        session->srp = NULL;
        return -1;
    }
    session_key = srp_verifier_get_session_key(verifier, &len_K);
    if (!session_key || !M2 || len_K != SRP_SESSION_KEY_SIZE) {
        srp_verifier_delete(verifier);
        return -2;
    }
    session->srp->proof_valid = true;
    memcpy(session->srp->session_key, session_key, len_K);
    memcpy(proof, M2, proof_len);
    srp_verifier_delete(verifier);
    return 0;
}
int
srp_confirm_pair_setup(pairing_session_t *session, pairing_t *pairing,
                       unsigned char *epk, unsigned char *auth_tag) {
    if (!session->srp || !session->srp->proof_valid) return -1;
    unsigned char aesKey[16] = {0}, aesIV[16] = {0};
    unsigned char hash[SHA512_DIGEST_LENGTH] = {0};
    unsigned char pk[ED25519_KEY_SIZE] = {0};
    /* decrypt client epk to get client pk, authenticate with auth_tag*/ 

    const char *salt = "Pair-Setup-AES-Key";
    sha_ctx_t *ctx = sha_init();
    sha_update(ctx, (const unsigned char *) salt, strlen(salt));
    sha_update(ctx, session->srp->session_key, SRP_SESSION_KEY_SIZE);
    sha_final(ctx, hash, NULL);
    sha_destroy(ctx);
    memcpy(aesKey, hash, 16);

    salt = "Pair-Setup-AES-IV";
    ctx = sha_init();
    sha_update(ctx, (const unsigned char *) salt, strlen(salt));
    sha_update(ctx, session->srp->session_key, SRP_SESSION_KEY_SIZE);
    sha_final(ctx, hash, NULL);
    sha_destroy(ctx);
    memcpy(aesIV, hash, 16);
    aesIV[15]++;

    /* SRP6a data is no longer needed */
    free(session->srp);
    session->srp = NULL;

    /* decrypt client epk to authenticate client using auth_tag */
    int pk_len_client  = gcm_decrypt(epk, ED25519_KEY_SIZE, pk, aesKey, aesIV, auth_tag);
    if (pk_len_client != ED25519_KEY_SIZE) return -1;

    /* success, from server viewpoint */
    memcpy(session->client_pk, pk, ED25519_KEY_SIZE);
    session->pair_setup = true;

    /* encrypt server epk so client can also authenticate server using auth_tag */
    pairing_get_public_key(pairing, pk);

    /* encryption  needs this previously undocumented additional "nonce" */
    aesIV[15]++;
    int epk_len = gcm_encrypt(pk, ED25519_KEY_SIZE, epk, aesKey, aesIV, auth_tag);
    return epk_len;    
}

void ed25519_pk_to_base64(const unsigned char *pk, char **pk64) {
    int len = 4 * ((ED25519_KEY_SIZE + 2) / 3) + 1;
    *pk64 = (char *)calloc(len, 1);
    if (*pk64) pk_to_base64(pk, ED25519_KEY_SIZE, *pk64, len);
}

char *pairing_session_client_key(pairing_session_t *session) {
    char *key = NULL;
    if (session->pair_setup) ed25519_pk_to_base64(session->client_pk, &key);
    return key;
}
