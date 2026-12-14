/**
 * @file uvbus_tls.h
 * @brief TLS session for the TCP transport (mbedTLS), internal.
 *
 * One uvbus_tls_t per connection. It owns the mbedTLS session, the trust
 * material parsed from the in-memory PEM config, the encrypted bytes libuv has
 * delivered but mbedTLS has not consumed yet, and the write queue that hands
 * encrypted records to uv_write.
 *
 * Compiled only with UVRPC_ENABLE_TLS; without it the transport never sees a
 * tls pointer and this header defines nothing.
 */

#ifndef UVBUS_TLS_H
#define UVBUS_TLS_H

#include "../include/uvbus.h"
#include <uv.h>

#ifdef UVRPC_ENABLE_TLS

#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/pk.h>

typedef struct uvbus_tls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cert;   /* our certificate chain */
    mbedtls_pk_context pkey; /* our private key */
    mbedtls_x509_crt ca;     /* trust anchors */
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;

    uv_stream_t* stream;    /* the TCP handle this session rides on */
    int handshake_done;
    int failed;

    /* Encrypted bytes received from libuv, not yet consumed by mbedTLS. */
    uint8_t* raw;
    size_t raw_len;
    size_t raw_cap;
} uvbus_tls_t;

/**
 * Parse the PEM config and prepare the session. The PEM strings are read here
 * and not kept, so the caller may release them afterwards.
 *
 * @param server_name Client only: SNI / hostname check target; NULL skips it.
 * @return UVBUS_OK or UVBUS_ERROR_INVALID_PARAM on bad PEM / setup failure.
 */
int uvbus_tls_init(uvbus_tls_t* tls, uv_stream_t* stream,
                   const uvbus_tls_config_t* cfg, int is_server,
                   const char* server_name);

/** Close the session (best-effort close_notify) and release everything. */
void uvbus_tls_free(uvbus_tls_t* tls);

/** Feed encrypted bytes as libuv delivers them. */
int uvbus_tls_feed(uvbus_tls_t* tls, const uint8_t* data, size_t len);

/** Drive the handshake. 1 = complete, 0 = wants more I/O, -1 = failed. */
int uvbus_tls_handshake(uvbus_tls_t* tls);

/** Read decrypted application bytes. >0 = bytes, 0 = wants I/O, -1 = EOF/error. */
int uvbus_tls_read(uvbus_tls_t* tls, uint8_t* out, size_t cap);

/** Encrypt and queue application bytes. UVBUS_OK or UVBUS_ERROR_IO. */
int uvbus_tls_write(uvbus_tls_t* tls, const uint8_t* data, size_t len);

#else /* !UVRPC_ENABLE_TLS */

/* Stubs so the transport code reads the same in both builds. tls is always
 * NULL when the feature is off (uvbus_config_set_tls refuses to enable it). */
typedef struct uvbus_tls uvbus_tls_t;

static inline int uvbus_tls_init(uvbus_tls_t* tls, uv_stream_t* stream,
                                 const uvbus_tls_config_t* cfg, int is_server,
                                 const char* server_name) {
    (void)tls; (void)stream; (void)cfg; (void)is_server; (void)server_name;
    return UVBUS_ERROR_NOT_IMPLEMENTED;
}
static inline void uvbus_tls_free(uvbus_tls_t* tls) { (void)tls; }
static inline int uvbus_tls_feed(uvbus_tls_t* tls, const uint8_t* data, size_t len) {
    (void)tls; (void)data; (void)len;
    return UVBUS_ERROR_NOT_IMPLEMENTED;
}
static inline int uvbus_tls_handshake(uvbus_tls_t* tls) { (void)tls; return -1; }
static inline int uvbus_tls_read(uvbus_tls_t* tls, uint8_t* out, size_t cap) {
    (void)tls; (void)out; (void)cap;
    return -1;
}
static inline int uvbus_tls_write(uvbus_tls_t* tls, const uint8_t* data, size_t len) {
    (void)tls; (void)data; (void)len;
    return UVBUS_ERROR_NOT_CONNECTED;
}

#endif /* UVRPC_ENABLE_TLS */

#endif /* UVBUS_TLS_H */
