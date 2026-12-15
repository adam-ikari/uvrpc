/**
 * @file uvbus_tls.c
 * @brief TLS session for the TCP transport (mbedTLS).
 *
 * The awkward part of TLS over libuv is that mbedTLS wants blocking-style
 * I/O while libuv is callback-driven. The bridge is a pair of BIO callbacks:
 *   - recv pulls from the encrypted bytes libuv already delivered (raw[]);
 *   - send encrypts into heap blocks and hands each one to uv_write, which
 *     owns it until its completion callback frees it.
 * mbedTLS then reports WANT_READ / WANT_WRITE and we return to the loop; the
 * next readable event feeds more bytes and drives it again.
 */

#include "uvbus_tls.h"

#ifdef UVRPC_ENABLE_TLS

#include "../include/uvrpc_allocator.h"
#include <string.h>
#include <stdio.h>

/* One queued encrypted record. The uv_write_t comes first so the completion
 * callback can free the whole block through its request pointer. */
typedef struct tls_write_block {
    uv_write_t req;
    char data[];
} tls_write_block_t;

static void tls_write_done(uv_write_t* req, int status) {
    if (status != 0) {
        UVBUS_LOG_ERROR("TLS write failed: %s", uv_strerror(status));
    }
    uvrpc_free(req);
}

/* mbedTLS send BIO: buffer the record and let libuv deliver it. Returning len
 * is honest because we take ownership of the bytes; delivery errors surface in
 * tls_write_done and on the read side when the connection drops. */
static int tls_send_cb(void* ctx, const unsigned char* buf, size_t len) {
    uvbus_tls_t* tls = (uvbus_tls_t*)ctx;

    if (!tls->stream || uv_is_closing((uv_handle_t*)tls->stream)) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }

    tls_write_block_t* block = (tls_write_block_t*)uvrpc_alloc(sizeof(*block) + len);
    if (!block) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    memcpy(block->data, buf, len);

    uv_buf_t b = uv_buf_init(block->data, (unsigned int)len);
    if (uv_write(&block->req, tls->stream, &b, 1, tls_write_done) != 0) {
        uvrpc_free(block);
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return (int)len;
}

/* mbedTLS recv BIO: consume from the raw buffer libuv filled. */
static int tls_recv_cb(void* ctx, unsigned char* buf, size_t len) {
    uvbus_tls_t* tls = (uvbus_tls_t*)ctx;
    if (tls->raw_len == 0) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    size_t n = len < tls->raw_len ? len : tls->raw_len;
    memcpy(buf, tls->raw, n);
    memmove(tls->raw, tls->raw + n, tls->raw_len - n);
    tls->raw_len -= n;
    return (int)n;
}

static int tls_parse_cert(mbedtls_x509_crt* crt, const char* pem) {
    /* mbedTLS takes the trailing NUL as part of the buffer length. */
    return mbedtls_x509_crt_parse(crt, (const unsigned char*)pem, strlen(pem) + 1);
}

int uvbus_tls_init(uvbus_tls_t* tls, uv_stream_t* stream,
                   const uvbus_tls_config_t* cfg, int is_server,
                   const char* server_name) {
    if (!tls) return UVBUS_ERROR_INVALID_PARAM;

    /* Zero first: every failure below leaves the struct safe to hand to
     * uvbus_tls_free(), which the caller does to release what was already
     * initialized. */
    memset(tls, 0, sizeof(*tls));

    if (!stream || !cfg) return UVBUS_ERROR_INVALID_PARAM;

    /* Mutual TLS: both directions must be able to present and verify. */
    if (!cfg->ca_pem || !cfg->cert_pem || !cfg->key_pem) {
        UVBUS_LOG_ERROR("TLS requires ca_pem, cert_pem and key_pem (mutual TLS)");
        return UVBUS_ERROR_INVALID_PARAM;
    }

    tls->stream = stream;

    mbedtls_ssl_init(&tls->ssl);
    mbedtls_ssl_config_init(&tls->conf);
    mbedtls_x509_crt_init(&tls->cert);
    mbedtls_pk_init(&tls->pkey);
    mbedtls_x509_crt_init(&tls->ca);
    mbedtls_entropy_init(&tls->entropy);
    mbedtls_ctr_drbg_init(&tls->ctr_drbg);

    static const unsigned char personalization[] = "uvrpc-tls";
    int ret = mbedtls_ctr_drbg_seed(&tls->ctr_drbg, mbedtls_entropy_func,
                                   &tls->entropy, personalization,
                                   sizeof(personalization) - 1);
    if (ret != 0) {
        UVBUS_LOG_ERROR("TLS: ctr_drbg seed failed: -0x%04x", (unsigned)-ret);
        return UVBUS_ERROR_IO;
    }

    ret = mbedtls_ssl_config_defaults(
        &tls->conf,
        is_server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
        MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        UVBUS_LOG_ERROR("TLS: config defaults failed: -0x%04x", (unsigned)-ret);
        return UVBUS_ERROR_IO;
    }
    mbedtls_ssl_conf_rng(&tls->conf, mbedtls_ctr_drbg_random, &tls->ctr_drbg);

    if (cfg->ca_pem) {
        ret = tls_parse_cert(&tls->ca, cfg->ca_pem);
        if (ret != 0) {
            UVBUS_LOG_ERROR("TLS: CA parse failed: -0x%04x", (unsigned)-ret);
            return UVBUS_ERROR_INVALID_PARAM;
        }
    }
    if (cfg->cert_pem) {
        ret = tls_parse_cert(&tls->cert, cfg->cert_pem);
        if (ret != 0) {
            UVBUS_LOG_ERROR("TLS: certificate parse failed: -0x%04x", (unsigned)-ret);
            return UVBUS_ERROR_INVALID_PARAM;
        }
    }
    if (cfg->key_pem) {
        ret = mbedtls_pk_parse_key(&tls->pkey, (const unsigned char*)cfg->key_pem,
                                  strlen(cfg->key_pem) + 1, NULL, 0,
                                  mbedtls_ctr_drbg_random, &tls->ctr_drbg);
        if (ret != 0) {
            UVBUS_LOG_ERROR("TLS: private key parse failed: -0x%04x", (unsigned)-ret);
            return UVBUS_ERROR_INVALID_PARAM;
        }
    }

    /* Mutual TLS: each side verifies the other against ca_pem. On the server
     * this also sends the certificate request, so the client always has to
     * present one. */
    mbedtls_ssl_conf_authmode(&tls->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&tls->conf, &tls->ca, NULL);

    ret = mbedtls_ssl_conf_own_cert(&tls->conf, &tls->cert, &tls->pkey);
    if (ret != 0) {
        UVBUS_LOG_ERROR("TLS: own cert failed: -0x%04x", (unsigned)-ret);
        return UVBUS_ERROR_INVALID_PARAM;
    }

    ret = mbedtls_ssl_setup(&tls->ssl, &tls->conf);
    if (ret != 0) {
        UVBUS_LOG_ERROR("TLS: ssl setup failed: -0x%04x", (unsigned)-ret);
        return UVBUS_ERROR_IO;
    }

    if (!is_server && server_name) {
        ret = mbedtls_ssl_set_hostname(&tls->ssl, server_name);
        if (ret != 0) {
            UVBUS_LOG_ERROR("TLS: hostname failed: -0x%04x", (unsigned)-ret);
            return UVBUS_ERROR_INVALID_PARAM;
        }
    }

    mbedtls_ssl_set_bio(&tls->ssl, tls, tls_send_cb, tls_recv_cb, NULL);
    return UVBUS_OK;
}

void uvbus_tls_free(uvbus_tls_t* tls) {
    if (!tls) return;

    /* Best effort: a half-open connection would only produce WANT_* here. */
    if (tls->handshake_done && !tls->failed) {
        (void)mbedtls_ssl_close_notify(&tls->ssl);
    }

    mbedtls_ssl_free(&tls->ssl);
    mbedtls_ssl_config_free(&tls->conf);
    mbedtls_x509_crt_free(&tls->cert);
    mbedtls_pk_free(&tls->pkey);
    mbedtls_x509_crt_free(&tls->ca);
    mbedtls_entropy_free(&tls->entropy);
    mbedtls_ctr_drbg_free(&tls->ctr_drbg);

    uvrpc_free(tls->raw);
    memset(tls, 0, sizeof(*tls));
}

int uvbus_tls_feed(uvbus_tls_t* tls, const uint8_t* data, size_t len) {
    if (!tls || (!data && len)) return UVBUS_ERROR_INVALID_PARAM;
    if (len == 0) return UVBUS_OK;

    /* Bound the buffered ciphertext. mbedTLS consumes it as the handshake or
     * the read progresses; if it never does, a peer must not be able to grow
     * this without limit. */
    if (tls->raw_len + len > 4u * 1024u * 1024u) {
        return UVBUS_ERROR_NO_MEMORY;
    }

    if (tls->raw_len + len > tls->raw_cap) {
        size_t cap = tls->raw_cap ? tls->raw_cap : 16384;
        while (cap < tls->raw_len + len) cap *= 2;
        uint8_t* grown = (uint8_t*)uvrpc_realloc(tls->raw, cap);
        if (!grown) return UVBUS_ERROR_NO_MEMORY;
        tls->raw = grown;
        tls->raw_cap = cap;
    }
    memcpy(tls->raw + tls->raw_len, data, len);
    tls->raw_len += len;
    return UVBUS_OK;
}

int uvbus_tls_handshake(uvbus_tls_t* tls) {
    if (!tls) return -1;
    if (tls->handshake_done) return 1;
    if (tls->failed) return -1;

    int ret = mbedtls_ssl_handshake(&tls->ssl);
    if (ret == 0) {
        tls->handshake_done = 1;
        return 1;
    }
    if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return 0;
    }

    UVBUS_LOG_ERROR("TLS handshake failed: -0x%04x", (unsigned)-ret);
    tls->failed = 1;
    return -1;
}

int uvbus_tls_read(uvbus_tls_t* tls, uint8_t* out, size_t cap) {
    if (!tls || !tls->handshake_done || tls->failed) return 0;

    int ret = mbedtls_ssl_read(&tls->ssl, out, cap);
    if (ret > 0) return ret;
    if (ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return -1;
    if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;

    UVBUS_LOG_ERROR("TLS read failed: -0x%04x", (unsigned)-ret);
    tls->failed = 1;
    return -1;
}

int uvbus_tls_write(uvbus_tls_t* tls, const uint8_t* data, size_t len) {
    if (!tls || !tls->handshake_done || tls->failed) return UVBUS_ERROR_NOT_CONNECTED;

    size_t off = 0;
    int stalled = 0;
    while (off < len) {
        int ret = mbedtls_ssl_write(&tls->ssl, data + off, len - off);
        if (ret > 0) {
            off += (size_t)ret;
            stalled = 0;
            continue;
        }
        if (ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            /* The send BIO buffers whatever it can, so one retry usually
             * makes progress. If it cannot (allocation keeps failing) give up
             * instead of spinning forever. */
            if (++stalled > 2) {
                UVBUS_LOG_ERROR("TLS write stalled");
                return UVBUS_ERROR_NO_MEMORY;
            }
            continue;
        }
        /* WANT_READ mid-write would need a peer record we cannot wait for
         * here without spinning. */
        UVBUS_LOG_ERROR("TLS write failed: -0x%04x", (unsigned)-ret);
        return UVBUS_ERROR_IO;
    }
    return UVBUS_OK;
}

#endif /* UVRPC_ENABLE_TLS */
