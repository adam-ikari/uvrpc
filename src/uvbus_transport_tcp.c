/**
 * UVBus TCP Transport Implementation
 */

#include "../include/uvbus.h"
#include "../include/uvbus_config.h"
#include "../include/uvrpc_allocator.h"
#include "uvbus_frame.h"
#include "uvbus_tls.h"
#include <string.h>
#include <stdlib.h>
#include <arpa/inet.h>
#include <netdb.h>

/* UVBUS_LOG / UVBUS_LOG_DEBUG / UVBUS_LOG_ERROR are provided by uvbus.h */

typedef struct uvbus_tcp_client uvbus_tcp_client_t;
typedef struct uvbus_tcp_server uvbus_tcp_server_t;

/* Forward declarations */
static void on_client_close(uv_handle_t* handle);
static void on_server_close(uv_handle_t* handle);

/* TCP client structure - optimized for cache locality */
struct uvbus_tcp_client {
    /* Frequently accessed fields - grouped together */
    int is_connected;
    int ref_count;  /* Reference counting for async cleanup */
    size_t read_pos;
    
    /* Pointer fields */
    char* host;
    void* parent_transport;
    void* client_connection;
    
    /* Integer fields */
    int port;
    
    /* LibUV handles - kept together at end */
    uv_tcp_t tcp_handle;
    uv_connect_t connect_req;
    uv_write_t write_req;

    /* TLS session when the bus was configured with it; NULL otherwise. The
     * encrypted bytes flow through it and the plaintext is framed into
     * read_buffer exactly as without TLS. */
    uvbus_tls_t* tls;
    /* Set once the TLS connect outcome has been reported, so a handshake
     * failure and a following EOF cannot both invoke connect_cb. */
    int connect_reported;
    /* Nonzero while the RPC layer is dispatching a request from this block.
     * That dispatch can run the event loop, and a disconnect processed inside
     * it must not close (and later free) the block the outer frame is still
     * reading. The close is deferred to the end of the dispatch instead. */
    int in_dispatch;
    int close_pending;
    
    /* Large buffer - placed at end to improve cache locality for small fields */
    uint8_t read_buffer[262144];  /* 256KB read buffer */
};

/* TCP server structure - optimized for cache locality */
struct uvbus_tcp_server {
    /* Frequently accessed fields - grouped together */
    int is_listening;
    int ref_count;  /* Reference counting for async cleanup */
    int client_count;
    int client_capacity;
    
    /* Pointer fields */
    char* host;
    uvbus_tcp_client_t** clients;
    void* parent_transport;
    
    /* Integer fields */
    int port;
    
    /* LibUV handle - kept at end */
    uv_tcp_t listen_handle;
};

/* Reference counting helpers */
static void ref_init(int* ref_count) {
    *ref_count = 1;
}

static int ref_inc(int* ref_count) {
    return ++(*ref_count);
}

static int ref_dec(int* ref_count) {
    return --(*ref_count);
}

/* Parse address */
static int parse_tcp_address(const char* address, char** host, int* port) {
    if (!address || !host || !port) {
        return -1;
    }
    
    /* Skip protocol prefix */
    const char* addr_start = address;
    if (strncmp(address, "tcp://", 6) == 0) {
        addr_start += 6;
    }
    
    /* Find port separator */
    const char* colon = strrchr(addr_start, ':');
    if (!colon) {
        return -1;
    }
    
    /* Extract host */
    size_t host_len = colon - addr_start;
    *host = (char*)uvrpc_alloc(host_len + 1);
    if (!*host) {
        return -1;
    }
    memcpy(*host, addr_start, host_len);
    (*host)[host_len] = '\0';

    /* Extract port. atoi() said yes to anything -- "abc" became 0 and
     * "70000" was truncated by htons() -- so an address that names no usable
     * port could still bind a random one and report success. A port is a
     * decimal number in 1..65535 or the address is wrong. */
    char* end = NULL;
    long value = strtol(colon + 1, &end, 10);
    if (end == colon + 1 || *end != '\0' || value < 1 || value > 65535) {
        uvrpc_free(*host);
        *host = NULL;
        return -1;
    }
    *port = (int)value;

    return 0;
}

/* TLS is per connection and only when the bus asked for it. */
static int tls_requested(uvbus_transport_t* transport) {
#ifdef UVRPC_ENABLE_TLS
    return transport && transport->parent_bus &&
           transport->parent_bus->config.tls_enabled;
#else
    (void)transport;
    return 0;
#endif
}

/* NULL when TLS is off. When TLS was requested but setup fails, the caller
 * must refuse the connection -- falling back to plaintext would silently
 * downgrade the peer that asked for TLS. */
static uvbus_tls_t* tls_create(uvbus_transport_t* transport, uv_stream_t* stream,
                              int is_server, const char* peer_host) {
#ifdef UVRPC_ENABLE_TLS
    if (!tls_requested(transport)) {
        return NULL;
    }
    uvbus_tls_t* tls = (uvbus_tls_t*)uvrpc_alloc(sizeof(uvbus_tls_t));
    if (!tls) {
        return NULL;
    }
    const uvbus_tls_config_t* cfg = &transport->parent_bus->config.tls;
    const char* name = cfg->server_name ? cfg->server_name : peer_host;
    if (uvbus_tls_init(tls, stream, cfg, is_server, name) != UVBUS_OK) {
        /* init may have already created mbedTLS contexts; release them. */
        uvbus_tls_free(tls);
        uvrpc_free(tls);
        return NULL;
    }
    return tls;
#else
    (void)transport; (void)stream; (void)is_server; (void)peer_host;
    return NULL;
#endif
}

static void tls_destroy(uvbus_tls_t* tls) {
    if (!tls) return;
    uvbus_tls_free(tls);
    uvrpc_free(tls);
}

/* A TLS client whose connection dies before the handshake finishes would
 * otherwise never see its connect callback. The RPC layer holds a reference
 * for that callback and only the callback returns it (see
 * callback-hold-refunded-on-synchronous-refusal), so the client would leak.
 * Report the failure exactly once. May free the client and transport through
 * the callback, so the caller must not touch either afterwards. */
static void tls_report_connect_failed(uvbus_transport_t* transport,
                                      uvbus_tcp_client_t* client) {
    if (!transport || !client || transport->is_server || !client->tls) return;
    if (transport->is_connected || client->connect_reported) return;
    client->connect_reported = 1;
    if (transport->connect_cb) {
        transport->connect_cb(UVBUS_ERROR_IO, transport->callback_ctx);
    }
}

/* Dispatch every complete frame already buffered in client->read_buffer. Shared
 * by the plaintext path and the TLS path, which differ only in how bytes get
 * into the buffer. */
static void tcp_process_frames(uvbus_transport_t* transport, uvbus_tcp_client_t* client) {
    /* Re-entered from a read callback that ran inside a dispatch: the outer
     * loop will drain what was just buffered, and processing it here would
     * dispatch the same frame twice. */
    if (client->in_dispatch) {
        return;
    }

    while (client->read_pos >= 4) {
        /* Parse frame length (big-endian) */
        uint32_t frame_size = (uint32_t)client->read_buffer[0] << 24 |
                              (uint32_t)client->read_buffer[1] << 16 |
                              (uint32_t)client->read_buffer[2] << 8 |
                              (uint32_t)client->read_buffer[3];

        /* Validate frame size - stricter limit for stability */
        if (frame_size == 0 || frame_size > UVBUS_DEFAULT_MAX_FRAME_SIZE) {
            /* Invalid frame size, reset buffer */
            UVBUS_LOG_ERROR("Invalid frame size (%u), resetting buffer", frame_size);
            client->read_pos = 0;
            break;
        }

        size_t total_size = 4 + frame_size;
        if (client->read_pos < total_size) {
            /* Not enough data yet */
            break;
        }

        /* Extract frame data (skip 4-byte length prefix) */
        if (transport->recv_cb) {
            /* Copy frame data to heap so callback can safely access it */
            uint8_t* frame_copy = (uint8_t*)uvrpc_alloc(frame_size);
            if (!frame_copy) {
                UVBUS_LOG_ERROR("Failed to allocate %u bytes for frame", frame_size);
                if (transport->error_cb) {
                    transport->error_cb(UVBUS_ERROR_NO_MEMORY, "Frame allocation failed", transport->callback_ctx);
                }
                /* One frame is lost, the stream is not. Resetting read_pos
                 * discarded every frame already buffered behind this one and,
                 * when the buffer ended mid-frame, left the parser at an
                 * offset that can never realign. Drop exactly this frame. */
                size_t remaining = client->read_pos - total_size;
                if (remaining > 0 && remaining < sizeof(client->read_buffer)) {
                    memmove(client->read_buffer, client->read_buffer + total_size, remaining);
                }
                client->read_pos = remaining;
                continue;
            }
            memcpy(frame_copy, client->read_buffer + 4, frame_size);

            /* Determine if this is server mode or client mode */
            client->in_dispatch = 1;
            if (transport->is_server) {
                /* Server mode: pass client context and server context */
                transport->recv_cb(frame_copy, frame_size, client, transport->recv_ctx);
            } else {
                /* Client mode: pass recv context */
                transport->recv_cb(frame_copy, frame_size, transport->recv_ctx, transport->recv_ctx);
            }
            client->in_dispatch = 0;

            /* Always free the frame copy after callback returns
             * This ensures cleanup even if callback forgets to free it */
            uvrpc_free(frame_copy);

            if (client->close_pending) {
                /* A disconnect was processed during the dispatch. The block
                 * must stay alive until this frame returns to libuv, so the
                 * actual close happens here, at the end of the callback. */
                client->close_pending = 0;
                client->parent_transport = NULL;
                uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
                return;
            }
        }

        /* Remove processed frame from buffer */
        size_t remaining = client->read_pos - total_size;
        if (remaining > 0 && remaining < sizeof(client->read_buffer)) {
            memmove(client->read_buffer, client->read_buffer + total_size, remaining);
        }
        client->read_pos = remaining;
    }
}

/*
 * An accepted connection is going away: take it out of the server's table and
 * say so, before its block is released.
 *
 * Both halves happen here rather than in on_client_close, and the order
 * matters. This is the one moment at which the transport is provably alive --
 * on_client_read is holding it -- so it is the only safe place to reach the
 * server through parent_transport; by the time the close actually runs, tcp_free
 * may already have released that. And the table has to be pruned before the
 * block goes, or the next broadcast walks a pointer to memory nobody owns.
 *
 * Compact rather than leaving a hole: several loops over clients[] index it
 * directly and the plain broadcast path dereferences clients[i] with no check
 * at all, so keeping the first client_count entries dense keeps all of them
 * correct without any of them having to change.
 *
 * The notification is kept separate from the table on purpose. What the layer
 * above needs is not "somebody left" but *which* of the connections it recorded
 * has ended, and it can only tell that by identity.
 */
static void tcp_forget_client(uvbus_transport_t* transport, uvbus_tcp_client_t* client) {
    uvbus_tcp_server_t* server;

    if (transport && transport->conn_close_cb) {
        transport->conn_close_cb(client, transport->conn_close_ctx);
    }

    if (!transport || !transport->is_server) {
        return;
    }

    server = (uvbus_tcp_server_t*)transport->impl.tcp_server;
    if (!server || !server->clients) {
        return;
    }

    for (int i = 0; i < server->client_count; i++) {
        if (server->clients[i] != client) {
            continue;
        }
        memmove(&server->clients[i],
                &server->clients[i + 1],
                (size_t)(server->client_count - i - 1) * sizeof(uvbus_tcp_client_t*));
        server->client_count--;
        return;
    }
}

/* Client read callback */
static void on_client_read(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
    if (!stream) return;

    UVBUS_LOG("on_client_read called, nread=%zd", nread);

    uvbus_tcp_client_t* client = (uvbus_tcp_client_t*)stream->data;
    if (!client) {
        UVBUS_LOG("on_client_read: client is NULL");
        uvrpc_free(buf->base);
        return;
    }

    /* Check if client is being closed */
    if (client->ref_count == 0) {
        UVBUS_LOG("on_client_read: client ref_count is 0");
        uvrpc_free(buf->base);
        return;
    }

    uvbus_transport_t* transport = (uvbus_transport_t*)client->parent_transport;
    if (!transport) {
        UVBUS_LOG("on_client_read: transport is NULL");
        uvrpc_free(buf->base);
        return;
    }

    if (nread < 0) {
        UVBUS_LOG("on_client_read: error nread=%zd (%s)", nread, uv_strerror(nread));
        if (nread == UV_ENOBUFS) {
            /* The alloc callback could not get a buffer. The peer is fine and
             * the bytes are still queued in the socket; libuv reads them on a
             * later turn. Treating this as a peer failure dropped a healthy
             * connection under memory pressure and left its pending call to
             * time out. */
            uvrpc_free(buf->base);
            return;
        }
        if (nread != UV_EOF) {
            if (transport->error_cb) {
                transport->error_cb(UVBUS_ERROR_IO, uv_strerror(nread), transport->callback_ctx);
            }
        }
        uvrpc_free(buf->base);

        /* Report on both sides. tcp_forget_client() fires the notification
         * before its own is_server guard, so it is safe to call here too, and
         * the client's bus needs it: without a word, uvrpc_client keeps
         * is_connected set after its server is gone and every later call is
         * accepted, written and left to time out. */
        tcp_forget_client(transport, client);

        /* A TLS client that never finished its handshake still owes the RPC
         * layer a connect outcome. This call may release the client and the
         * transport, so nothing below may run for it. */
        if (!transport->is_server) {
            if (!transport->is_connected) {
                tls_report_connect_failed(transport, client);
                return;
            }
            /* The peer closed our connection. Clear the flag the send path
             * reads, or the next send is written into a half-closed socket and
             * reported as UVBUS_OK. A connected TLS client must not go through
             * tls_report_connect_failed(): it would report the connect a second
             * time, as a failure. */
            transport->is_connected = 0;
            return;
        }

        /* What stays server-only is the teardown. on_client_read also serves
         * the client's own connection to a server, and there the block belongs
         * to uvrpc_client, which will close it and free it itself -- closing
         * it here would put that pointer in front of memory already given
         * back. */
        if (transport->is_server) {
            /* The peer is gone. Reporting it was all this used to do -- no
             * close, no removal, no word to the layer above -- which left the
             * connection's block (256 KB; the read buffer lives inside it)
             * sitting in the server's table until teardown, and left the
             * server's client count permanently at least one too high. */
            if (client->in_dispatch) {
                /* Closed at the end of the dispatch; this frame still owns
                 * the block. */
                client->close_pending = 1;
                return;
            }
            client->parent_transport = NULL;
            uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
        }
        return;
    }

    if (nread > 0) {
        UVBUS_LOG("on_client_read: received %zd bytes, read_pos=%zu", nread, client->read_pos);

        if (client->tls) {
            /* Encrypted bytes go to mbedTLS; only the decrypted stream is
             * framed. A handshake that completes here finishes the connect
             * for a client, because on_client_connect could not. */
            if (uvbus_tls_feed(client->tls, (const uint8_t*)buf->base,
                               (size_t)nread) != UVBUS_OK) {
                uvrpc_free(buf->base);
                return;
            }
            uvrpc_free(buf->base);

            int hs = uvbus_tls_handshake(client->tls);
            if (hs < 0) {
                if (transport->error_cb) {
                    transport->error_cb(UVBUS_ERROR_IO, "TLS handshake failed",
                                        transport->callback_ctx);
                }
                tcp_forget_client(transport, client);
                if (transport->is_server) {
                    client->parent_transport = NULL;
                    uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
                } else {
                    /* The client block belongs to the layer above; report the
                     * failure and let it close, exactly as a plain connect
                     * failure does. This may free everything. */
                    tls_report_connect_failed(transport, client);
                }
                return;
            }
            if (hs == 0) {
                return;  /* more records needed */
            }
            if (!transport->is_server && !transport->is_connected) {
                transport->is_connected = 1;
                if (transport->parent_bus) {
                    transport->parent_bus->is_active = 1;
                }
                if (transport->connect_cb) {
                    transport->connect_cb(UVBUS_OK, transport->callback_ctx);
                }
            }

            for (;;) {
                uint8_t plain[16384];
                int n = uvbus_tls_read(client->tls, plain, sizeof(plain));
                if (n == 0) {
                    break;  /* wants more I/O */
                }
                if (n < 0) {
                    tcp_forget_client(transport, client);
                    if (transport->is_server) {
                        client->parent_transport = NULL;
                        uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
                    }
                    return;
                }
                if ((size_t)n > sizeof(client->read_buffer) - client->read_pos) {
                    UVBUS_LOG_ERROR("TLS plaintext overflow, closing connection");
                    tcp_forget_client(transport, client);
                    if (transport->is_server) {
                        client->parent_transport = NULL;
                        uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
                    }
                    return;
                }
                memcpy(client->read_buffer + client->read_pos, plain, (size_t)n);
                client->read_pos += (size_t)n;
                tcp_process_frames(transport, client);
            }
            return;
        }

        /* Add data to client's read buffer with strict bounds checking */
        if (nread > 0 && client->read_pos < sizeof(client->read_buffer) &&
            (size_t)nread <= sizeof(client->read_buffer) - client->read_pos) {
            memcpy(client->read_buffer + client->read_pos, buf->base, nread);
            client->read_pos += nread;
        } else {
            /* Buffer overflow detected - close connection to prevent attacks */
            UVBUS_LOG_ERROR("Buffer overflow detected: read_pos=%zu, nread=%zd, buffer_size=%zu",  /* cppcheck-suppress invalidPrintfArgType_sint */
                    client->read_pos, nread, sizeof(client->read_buffer));
            uvrpc_free(buf->base);
            /* Every other close goes through this: tell the layer above and
             * take the client out of the server's table. Closing the handle
             * alone left the RPC ledger holding the client forever and the
             * table holding a pointer to a block on_client_close would free. */
            tcp_forget_client(transport, client);
            if (!transport->is_server) {
                /* The block belongs to uvrpc_client, which closes it; stop
                 * reading and clear the flag the send path checks. */
                uv_read_stop((uv_stream_t*)&client->tcp_handle);
                transport->is_connected = 0;
                return;
            }
            if (client->in_dispatch) {
                /* Closed at the end of the dispatch; this frame still owns
                 * the block. */
                client->close_pending = 1;
                return;
            }
            client->parent_transport = NULL;
            if (!uv_is_closing((uv_handle_t*)&client->tcp_handle)) {
                uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
            }
            return;
        }

        /* Process complete frames */
        tcp_process_frames(transport, client);
    }

    uvrpc_free(buf->base);
}


/* Client alloc callback */
static void on_client_alloc(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf) {
    (void)handle;  /* Buffer allocation is independent of the specific handle */
    /* Allocate buffer based on suggested size */
    size_t alloc_size = suggested_size;
    if (alloc_size < 65536) {
        alloc_size = 65536;  /* 64KB minimum for high concurrency */
    }
    buf->base = (char*)uvrpc_alloc(alloc_size);
    /* libuv's contract for a failed allocation is base NULL and len 0. It
     * reports UV_ENOBUFS to the read callback either way, but a nonzero len
     * next to a NULL base describes a buffer that does not exist. */
    buf->len = buf->base ? alloc_size : 0;
}

/* Server connection callback */
static void on_server_connection(uv_stream_t* server, int status) {
    if (!server) {
        return;
    }
    
    uvbus_transport_t* transport = (uvbus_transport_t*)server->data;
    if (!transport) {
        return;
    }
    
    if (status < 0) {
        if (transport->error_cb) {
            transport->error_cb(UVBUS_ERROR_IO, uv_strerror(status), transport->callback_ctx);
        }
        return;
    }
    
    uvbus_tcp_server_t* tcp_server = (uvbus_tcp_server_t*)transport->impl.tcp_server;
    if (!tcp_server) {
        return;
    }
    
    /* Check client limit */
    if (tcp_server->client_count >= UVBUS_MAX_CLIENTS) {
        /* At capacity -- but the handshake is already done. The kernel
         * answered the peer's SYN before this callback ran, so the peer is
         * connected as of now, and returning here would leave it connected to
         * nothing: nothing reads it, nothing writes it, and nothing ever ends
         * it. A peer that has not written yet -- a health probe, a pool
         * member opening its socket early, an RPC client before its first
         * request -- sees a healthy, silent connection and waits out its own
         * deadline for a server that will never answer.
         *
         * Accept it only in order to close it, so the peer gets the FIN that
         * is the one thing a refused connection can be told. The block goes
         * with the close: ref_init leaves ref_count at 1 and on_client_close
         * releases it, the same arrangement the realloc-failure path below
         * relies on. This one is never added to the table and never reads, so
         * there is nothing else to undo. */
        if (transport->loop) {
            uvbus_tcp_client_t* refused =
                (uvbus_tcp_client_t*)uvrpc_alloc(sizeof(uvbus_tcp_client_t));
            if (refused) {
                memset(refused, 0, sizeof(uvbus_tcp_client_t));
                ref_init(&refused->ref_count);
                uv_tcp_init(transport->loop, &refused->tcp_handle);
                refused->tcp_handle.data = refused;

                /* Closed either way: on success to end the connection, on
                 * failure to release the handle. */
                (void)uv_accept(server, (uv_stream_t*)&refused->tcp_handle);
                uv_close((uv_handle_t*)&refused->tcp_handle, on_client_close);
            }
        }

        if (transport->error_cb) {
            transport->error_cb(UVBUS_ERROR_MAX_CLIENTS, "Maximum clients reached (1024)", transport->callback_ctx);
        }
        return;
    }
    
    /* Create new client connection */
    uvbus_tcp_client_t* client = (uvbus_tcp_client_t*)uvrpc_alloc(sizeof(uvbus_tcp_client_t));
    if (!client) {
        return;
    }
    
    memset(client, 0, sizeof(uvbus_tcp_client_t));
    
    /* Initialize reference count */
    ref_init(&client->ref_count);
    
    /* Initialize TCP handle */
    if (!transport->loop) {
        uvrpc_free(client);
        return;
    }
    
    uv_tcp_init(transport->loop, &client->tcp_handle);
    client->tcp_handle.data = client;
    
    /* Optimize socket buffers for accepted connections */
    uv_tcp_nodelay(&client->tcp_handle, 1);  /* Disable Nagle algorithm */
    
    /* Accept connection */
    if (uv_accept(server, (uv_stream_t*)&client->tcp_handle) == 0) {
        /* Expand client list if needed */
        if (tcp_server->client_count >= tcp_server->client_capacity) {
            int new_capacity = tcp_server->client_capacity * 2;
            if (new_capacity > UVBUS_MAX_CLIENTS) {
                new_capacity = UVBUS_MAX_CLIENTS;
            }
            uvbus_tcp_client_t** new_clients = (uvbus_tcp_client_t**)uvrpc_realloc(
                tcp_server->clients,
                sizeof(uvbus_tcp_client_t*) * new_capacity
            );
            if (!new_clients) {
                /* The handle is inside this block, so the block goes with the
                 * close. ref_init left ref_count at 1 and on_client_close is
                 * what releases it. */
                uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
                return;
            }
            tcp_server->clients = new_clients;
            tcp_server->client_capacity = new_capacity;
        }
        
        /* Add to client list */
        tcp_server->clients[tcp_server->client_count++] = client;
        
        /* Set parent reference */
        client->parent_transport = transport;

        /* TLS requested means TLS required: refuse rather than fall back. */
        if (tls_requested(transport)) {
            client->tls = tls_create(transport, (uv_stream_t*)&client->tcp_handle,
                                     1, NULL);
            if (!client->tls) {
                if (transport->error_cb) {
                    transport->error_cb(UVBUS_ERROR_INVALID_PARAM,
                                        "TLS setup failed", transport->callback_ctx);
                }
                tcp_server->client_count--;
                uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
                return;
            }
        }
        
        /* Start reading */
        if (uv_read_start((uv_stream_t*)&client->tcp_handle, on_client_alloc, on_client_read) != 0) {
            /* Failed to start reading, remove from list and close */
            tcp_server->client_count--;
            uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
        }
    } else {
        uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
    }
}

/* Cleanup callbacks */
static void on_client_close(uv_handle_t* handle) {
    uvbus_tcp_client_t* client = (uvbus_tcp_client_t*)handle->data;
    if (!client) return;
    
    /* Clear the handle data to prevent double free */
    handle->data = NULL;
    
    if (ref_dec(&client->ref_count) == 0) {
        /* Free resources when ref count reaches 0 */
        if (client->host) {
            uvrpc_free(client->host);
        }
        tls_destroy(client->tls);
        uvrpc_free(client);
    }
}

static void on_server_close(uv_handle_t* handle) {
    uvbus_tcp_server_t* server = (uvbus_tcp_server_t*)handle->data;
    if (!server) return;
    
    if (ref_dec(&server->ref_count) == 0) {
        /* Free resources when ref count reaches 0 */
        if (server->host) {
            uvrpc_free(server->host);
        }
        if (server->clients) {
            uvrpc_free(server->clients);
        }
        uvrpc_free(server);
    }
}

/* Client connect callback */
static void on_client_connect(uv_connect_t* req, int status) {
    if (!req) {
        return;
    }

    uvbus_transport_t* transport = (uvbus_transport_t*)req->data;
    if (!transport) {
        return;
    }

    /* Drop the reference tcp_connect took. If the application released the
     * transport while the attempt was in flight, this is the last one and the
     * struct is reclaimed here rather than in tcp_free. */
    int last_ref = (ref_dec(&transport->ref_count) == 0);

    if (status == 0) {
        /* Start reading before claiming the connection works. uv_read_start
         * can fail -- running out of descriptors under load is one way -- and
         * a connection that will never read is not a connection: the caller
         * would be handed a client that reports itself connected and answers
         * nothing, with no way to tell that apart from a slow server. Report
         * it as a failed connect instead, and only mark the transport
         * connected once reading has actually started.
         *
         * Not an early return: the last_ref release below still has to run. */
        uvbus_tcp_client_t* client = (uvbus_tcp_client_t*)transport->impl.tcp_client;
        int read_err = client
            ? uv_read_start((uv_stream_t*)&client->tcp_handle,
                            on_client_alloc, on_client_read)
            : UV_ENOMEM;

        if (read_err != 0) {
            UVBUS_LOG_ERROR("Failed to start reading: %s", uv_strerror(read_err));
            if (transport->connect_cb) {
                transport->connect_cb(UVBUS_ERROR_IO, transport->callback_ctx);
            }
        } else if (client && client->tls) {
            /* TLS: the connection is usable only after the handshake, which
             * needs records from the peer. Report success now only if it
             * finished synchronously; otherwise on_client_read finishes it. */
            int hs = uvbus_tls_handshake(client->tls);
            if (hs == 1) {
                transport->is_connected = 1;
                if (transport->parent_bus) {
                    transport->parent_bus->is_active = 1;
                }
                if (transport->connect_cb) {
                    transport->connect_cb(UVBUS_OK, transport->callback_ctx);
                }
            } else if (hs < 0) {
                tls_report_connect_failed(transport, client);
            }
        } else {
            transport->is_connected = 1;

            /* Set bus is_active flag - this is critical for sending to work */
            if (transport->parent_bus) {
                transport->parent_bus->is_active = 1;
            }

            if (transport->connect_cb) {
                transport->connect_cb(UVBUS_OK, transport->callback_ctx);
            }
        }
    } else {
        UVBUS_LOG_ERROR("Connection failed: %s", uv_strerror(status));
        if (transport->connect_cb) {
            transport->connect_cb(UVBUS_ERROR_IO, transport->callback_ctx);
        }
    }

    if (last_ref) {
        uvrpc_free(transport);
    }
}

/* Shared broadcast buffer with refcount */
typedef struct {
    uint8_t* data;      /* Frame data (4-byte length prefix + payload) */
    size_t size;        /* Total frame size */
    int ref_count;          /* Refcount for shared broadcast buffer, starts at eligible_count */
} tcp_broadcast_buf_t;

/* Broadcast write callback - decrements shared refcount */
static void on_broadcast_write(uv_write_t* req, int status) {
    if (status != 0) {
        UVBUS_LOG("Broadcast write failed: %s", uv_strerror(status));
    }

    tcp_broadcast_buf_t* shared = (tcp_broadcast_buf_t*)req->data;
    if (shared && ref_dec(&shared->ref_count) == 0) {
        /* Last write completed - free shared buffer and frame data */
        uvrpc_free(shared->data);
        uvrpc_free(shared);
    }
    uvrpc_free(req);
}

/* Write callback */
static void on_write(uv_write_t* req, int status) {
    UVBUS_LOG("Write completed, status=%d", status);
    
    if (status != 0) {
        UVBUS_LOG("Write failed: %s", uv_strerror(status));
    }
    
    uvrpc_free(req->data);
    uvrpc_free(req);
}

/* TCP vtable functions */
static int tcp_listen(void* impl_ptr, const char* address);
static int tcp_connect(void* impl_ptr, const char* address);
static void tcp_disconnect(void* impl_ptr);
static int tcp_send(void* impl_ptr, const uint8_t* data, size_t size);
static int tcp_send_to(void* impl_ptr, const uint8_t* data, size_t size, void* target);
static int tcp_broadcast(void* impl_ptr, const uint8_t* data, size_t size);
static void tcp_free(void* impl_ptr);

/* Global vtable for TCP */
static const uvbus_transport_vtable_t tcp_vtable = {
    .listen = tcp_listen,
    .connect = tcp_connect,
    .disconnect = tcp_disconnect,
    .send = tcp_send,
    .send_to = tcp_send_to,
    .broadcast = tcp_broadcast,
    .free = tcp_free
};

/* TCP listen implementation */
static int tcp_listen(void* impl_ptr, const char* address) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (!transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    /* Parse address */
    char* host = NULL;
    int port = 0;
    if (parse_tcp_address(address, &host, &port) != 0) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* The host has to be an IPv4 literal: this transport never resolves a
     * name. uv_ip4_addr() is the only thing that decides that, and its
     * failure used to be discarded -- libuv zeroes the sockaddr first, so a
     * typo'd host became 0.0.0.0 and the bind below happily listened on
     * every interface (the wildcard is a valid bind) while reporting the
     * address the caller asked for. Refuse instead of reinterpreting. */
    struct sockaddr_in addr;
    if (uv_ip4_addr(host, port, &addr) != 0) {
        uvrpc_free(host);
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Create server */
    uvbus_tcp_server_t* server = (uvbus_tcp_server_t*)uvrpc_alloc(sizeof(uvbus_tcp_server_t));
    if (!server) {
        uvrpc_free(host);
        return UVBUS_ERROR_NO_MEMORY;
    }
    
    memset(server, 0, sizeof(uvbus_tcp_server_t));
    server->host = host;
    server->port = port;
    server->parent_transport = transport;
    ref_init(&server->ref_count);
    server->clients = (uvbus_tcp_client_t**)uvrpc_alloc(sizeof(uvbus_tcp_client_t*) * UVBUS_INITIAL_CLIENT_CAPACITY);
    if (!server->clients) {
        /* Nothing was initialized on the handle yet, so the block can go back
         * directly. Reporting OK here left the first accepted connection
         * storing through a NULL table. */
        uvrpc_free(host);
        uvrpc_free(server);
        return UVBUS_ERROR_NO_MEMORY;
    }
    server->client_capacity = UVBUS_INITIAL_CLIENT_CAPACITY;
    server->client_count = 0;
    
    /* Initialize TCP handle */
    uv_tcp_init(transport->loop, &server->listen_handle);
    server->listen_handle.data = transport;
    
    /* Bind to address (validated above) */
    if (uv_tcp_bind(&server->listen_handle, (const struct sockaddr*)&addr, 0) != 0) {
        /* The listen handle sits inside this block, and uv_close() only queues,
         * so the block has to go with the callback rather than now. The repoint
         * is the same one tcp_disconnect makes below and for the same reason:
         * listen_handle.data is the transport so on_server_connection() can read
         * it, but bind has failed, so nothing is listening and that callback can
         * no longer fire -- while on_server_close() expects the server, and it
         * frees host, clients and the block together. */
        server->listen_handle.data = server;
        uv_close((uv_handle_t*)&server->listen_handle, on_server_close);
        return UVBUS_ERROR_IO;
    }
    
    /* Listen */
    if (uv_listen((uv_stream_t*)&server->listen_handle, UVBUS_BACKLOG, on_server_connection) != 0) {
        /* uv_listen() failed, so the connection callback was never armed. */
        server->listen_handle.data = server;
        uv_close((uv_handle_t*)&server->listen_handle, on_server_close);
        return UVBUS_ERROR_IO;
    }
    
    server->is_listening = 1;
    transport->is_connected = 1;
    transport->impl.tcp_server = (void*)server;
    
    /* Set bus as active - server is ready to accept connections */
    if (transport->parent_bus) {
        transport->parent_bus->is_active = 1;
    }
    
    return UVBUS_OK;
}

/* TCP connect implementation */
static int tcp_connect(void* impl_ptr, const char* address) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    /* Parse address */
    char* host = NULL;
    int port = 0;
    if (parse_tcp_address(address, &host, &port) != 0) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Same rule as tcp_listen(): an unresolved name is not 0.0.0.0. */
    struct sockaddr_in addr;
    if (uv_ip4_addr(host, port, &addr) != 0) {
        uvrpc_free(host);
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    /* Create client */
    uvbus_tcp_client_t* client = (uvbus_tcp_client_t*)uvrpc_alloc(sizeof(uvbus_tcp_client_t));
    if (!client) {
        uvrpc_free(host);
        return UVBUS_ERROR_NO_MEMORY;
    }
    
    memset(client, 0, sizeof(uvbus_tcp_client_t));
    client->host = host;
    client->port = port;
    client->parent_transport = transport;
    ref_init(&client->ref_count);
    
    /* Initialize TCP handle */
    uv_tcp_init(transport->loop, &client->tcp_handle);
    client->tcp_handle.data = client;  /* Set to client so on_client_read can find it */
    
    /* Optimize socket buffers for better memory usage */
    uv_tcp_nodelay(&client->tcp_handle, 1);  /* Disable Nagle algorithm for low latency */
    /* Note: We use default socket buffer sizes which are auto-tuned by the OS */
    
    /* TLS requested means TLS required; host is the default verification
     * name so a client verifies the server it dialed. */
    if (tls_requested(transport)) {
        client->tls = tls_create(transport, (uv_stream_t*)&client->tcp_handle,
                                 0, host);
        if (!client->tls) {
            uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
            return UVBUS_ERROR_INVALID_PARAM;
        }
    }

    /* Connect to the address validated above. */
    transport->impl.tcp_client = (void*)client;
    client->connect_req.data = transport;
    
    /* Hold the transport for as long as the request can still fire. The
     * callback reads req->data, so releasing it before the attempt completes
     * leaves the callback dereferencing freed memory -- which is exactly what
     * "connect, give up, free the client" does. */
    ref_inc(&transport->ref_count);

    int connect_result = uv_tcp_connect(&client->connect_req, &client->tcp_handle,
                                        (const struct sockaddr*)&addr, on_client_connect);
    if (connect_result != 0) {
        /* The request was refused on the spot, so on_client_connect will never
         * run -- and it is the only place that drops the hold taken above and
         * closes the client handle. Undo both here: the transport would
         * otherwise keep a reference nothing can release, and the caller would
         * wait for a callback that cannot come. on_client_close owns the client
         * block (host and TLS included) after this. */
        transport->impl.tcp_client = NULL;
        ref_dec(&transport->ref_count);
        uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
        return connect_result == UV_ENOMEM ? UVBUS_ERROR_NO_MEMORY : UVBUS_ERROR_IO;
    }

    return UVBUS_OK;
}

/* TCP disconnect implementation */
static void tcp_disconnect(void* impl_ptr) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return;
    }
    
    if (transport->is_server && transport->impl.tcp_server) {
        uvbus_tcp_server_t* server = (uvbus_tcp_server_t*)transport->impl.tcp_server;
        /* Close all client connections */
        for (int i = 0; i < server->client_count; i++) {
            if (server->clients[i]) {
                uvbus_tcp_client_t* client = server->clients[i];
                /* Remove from list first to prevent double close */
                server->clients[i] = NULL;
                /* Clear parent reference to prevent access during cleanup */
                client->parent_transport = NULL;
                /* Close TCP handle */
                if (!uv_is_closing((uv_handle_t*)&client->tcp_handle)) {
                    /* No ref_inc: ref_init left the count at 1 and this
                     * callback is what releases it. Adding one here made the
                     * count land on 1, so on_client_close never reached 0 and
                     * the struct -- 256 KB, it embeds the read buffer -- was
                     * never freed. */
                    uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
                } else {
                    /* Handle already closing, free immediately */
                    if (client->host) {
                        uvrpc_free(client->host);
                    }
                    uvrpc_free(client);
                }
            }
        }
        uvrpc_free(server->clients);
        server->clients = NULL;
        server->client_count = 0;
        
        /* Close listen handle. No ref_dec here: ref_init left the count at 1
         * and on_server_close is what releases it, so decrementing on both
         * sides drove it to -1 and the server struct and its host string were
         * never freed. This is the same shape as the client path below. */
        /* The listen handle's data is the transport while listening --
         * on_server_connection needs it -- but on_server_close expects the
         * server, and by the time that callback runs tcp_free has already
         * released the transport. Re-point it before closing, exactly as the
         * UDP transport does, so each of the two callbacks sees the type it
         * expects. */
        server->listen_handle.data = server;
        if (!uv_is_closing((uv_handle_t*)&server->listen_handle)) {
            uv_close((uv_handle_t*)&server->listen_handle, on_server_close);
        }
        
        transport->impl.tcp_server = NULL;
    } else if (!transport->is_server && transport->impl.tcp_client) {
        uvbus_tcp_client_t* client = (uvbus_tcp_client_t*)transport->impl.tcp_client;
        /* Clear the pointer first to prevent double disconnect */
        transport->impl.tcp_client = NULL;
        /* Clear parent reference */
        client->parent_transport = NULL;
        /* Close TCP handle */
        if (!uv_is_closing((uv_handle_t*)&client->tcp_handle)) {
            uv_close((uv_handle_t*)&client->tcp_handle, on_client_close);
        } else {
            /* Handle already closing, free immediately */
            if (client->host) {
                uvrpc_free(client->host);
            }
            uvrpc_free(client);
        }
    }
    
    transport->is_connected = 0;
}

/* TCP send implementation */
static int tcp_send(void* impl_ptr, const uint8_t* data, size_t size) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!transport->is_connected) {
        return UVBUS_ERROR_NOT_CONNECTED;
    }

    /* Allocate buffer with 4-byte frame length prefix */
    size_t total_size = 4 + size;
    uint8_t* frame_data = (uint8_t*)uvrpc_alloc(total_size);
    if (!frame_data) {
        return UVBUS_ERROR_NO_MEMORY;
    }

    /* Big-endian 4-byte prefix + payload; see uvbus_frame.h. */
    uvbus_frame_write(frame_data, data, size);

    if (transport->is_server) {
        uvbus_tcp_server_t* server = (uvbus_tcp_server_t*)transport->impl.tcp_server;
        /* Broadcast to all clients */
        for (int i = 0; i < server->client_count; i++) {
            if (server->clients[i]->tls) {
                (void)uvbus_tls_write(server->clients[i]->tls, frame_data, total_size);
                continue;
            }
            uv_write_t* req = (uv_write_t*)uvrpc_alloc(sizeof(uv_write_t));
            if (!req) {
                continue;
            }

            /* Copy frame data for this write */
            uint8_t* data_copy = (uint8_t*)uvrpc_alloc(total_size);
            if (!data_copy) {
                uvrpc_free(req);
                continue;
            }
            memcpy(data_copy, frame_data, total_size);

            uv_buf_t buf = uv_buf_init((char*)data_copy, total_size);
            req->data = data_copy;

            /* libuv only calls on_write for a request it actually queued, so
             * a synchronous failure here would never free either allocation
             * -- and this loop has no caller to report to. Release them and
             * carry on with the rest of the peers. */
            if (uv_write(req, (uv_stream_t*)&server->clients[i]->tcp_handle,
                         &buf, 1, on_write) != 0) {
                uvrpc_free(data_copy);
                uvrpc_free(req);
            }
        }
    } else {
        uvbus_tcp_client_t* client = (uvbus_tcp_client_t*)transport->impl.tcp_client;
        if (client->tls) {
            int tls_rc = uvbus_tls_write(client->tls, frame_data, total_size);
            uvrpc_free(frame_data);
            return tls_rc;
        }
        /* Send to server */
        uv_write_t* req = (uv_write_t*)uvrpc_alloc(sizeof(uv_write_t));
        if (!req) {
            uvrpc_free(frame_data);
            return UVBUS_ERROR_NO_MEMORY;
        }

        uv_buf_t buf = uv_buf_init((char*)frame_data, total_size);
        req->data = frame_data;  /* Set req->data for cleanup in on_write callback */

        /* Write the data */
        int write_result = uv_write(req, (uv_stream_t*)&client->tcp_handle, &buf, 1, on_write);
        if (write_result != 0) {
            uvrpc_free(frame_data);
            uvrpc_free(req);
            
            /* UV_ENOBUFS indicates buffer is completely full */
            if (write_result == UV_ENOBUFS) {
                /* Return error to application layer - let caller handle retry/backpressure */
                return UVBUS_ERROR_BUFFER_FULL;
            }
            return UVBUS_ERROR_IO;
        }
        
        /* Note: frame_data is now owned by the write request, don't free it here */
        return UVBUS_OK;
    }

    /* The server branch copies frame_data into a per-client buffer and hands
     * only the copy to libuv. The template is not owned by a write request, so
     * it would otherwise leak once per uvbus_send() on a server bus. */
    uvrpc_free(frame_data);
    return UVBUS_OK;
}

/* TCP send to specific client implementation */
static int tcp_send_to(void* impl_ptr, const uint8_t* data, size_t size, void* target) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    uvbus_tcp_client_t* client = (uvbus_tcp_client_t*)target;
    if (!client) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Check if TCP handle is closing or closed */
    if (uv_is_closing((uv_handle_t*)&client->tcp_handle)) {
        return UVBUS_ERROR_NOT_CONNECTED;
    }

    /* Allocate buffer with 4-byte frame length prefix */
    size_t total_size = 4 + size;
    uint8_t* frame_data = (uint8_t*)uvrpc_alloc(total_size);
    if (!frame_data) {
        return UVBUS_ERROR_NO_MEMORY;
    }

    /* Big-endian 4-byte prefix + payload; see uvbus_frame.h. */
    uvbus_frame_write(frame_data, data, size);

    if (client->tls) {
        int tls_rc = uvbus_tls_write(client->tls, frame_data, total_size);
        uvrpc_free(frame_data);
        return tls_rc;
    }

    uv_write_t* req = (uv_write_t*)uvrpc_alloc(sizeof(uv_write_t));
    if (!req) {
        uvrpc_free(frame_data);
        return UVBUS_ERROR_NO_MEMORY;
    }

    uv_buf_t buf = uv_buf_init((char*)frame_data, total_size);
    req->data = frame_data;

    int write_result = uv_write(req, (uv_stream_t*)&client->tcp_handle, &buf, 1, on_write);
    if (write_result != 0) {
        uvrpc_free(frame_data);
        uvrpc_free(req);
        if (write_result == UV_ENOBUFS) {
            return UVBUS_ERROR_BUFFER_FULL;
        }
        return UVBUS_ERROR_IO;
    }

    return UVBUS_OK;
}

/* TCP broadcast implementation - shared buffer with refcount */
static int tcp_broadcast(void* impl_ptr, const uint8_t* data, size_t size) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Reject a payload that is not there before building a frame out of it.
     * The frame is built by copying `size` bytes out of data, and the client
     * count is only consulted after that -- so with a peer connected this
     * was a read from an address that does not exist. The other three
     * transports already make this check; uvbus_broadcast() does not make it
     * for them. */
    if (!data || size == 0) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!transport->is_connected) {
        return UVBUS_ERROR_NOT_CONNECTED;
    }

    uvbus_tcp_server_t* server = (uvbus_tcp_server_t*)transport->impl.tcp_server;
    if (!server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* No clients - nothing to do */
    if (server->client_count == 0) {
        return UVBUS_OK;
    }

    /* Allocate shared broadcast buffer */
    tcp_broadcast_buf_t* shared = (tcp_broadcast_buf_t*)uvrpc_alloc(sizeof(tcp_broadcast_buf_t));
    if (!shared) {
        return UVBUS_ERROR_NO_MEMORY;
    }

    /* Allocate and fill frame data once (4-byte big-endian length prefix + payload) */
    size_t total_size = 4 + size;
    uint8_t* frame_data = (uint8_t*)uvrpc_alloc(total_size);
    if (!frame_data) {
        uvrpc_free(shared);
        return UVBUS_ERROR_NO_MEMORY;
    }

    /* Big-endian 4-byte prefix + payload; see uvbus_frame.h. */
    uvbus_frame_write(frame_data, data, size);

    shared->data = frame_data;
    shared->size = total_size;

    /* Count eligible clients (non-NULL, not closing) for refcount */
    int eligible_count = 0;
    for (int i = 0; i < server->client_count; i++) {
        uvbus_tcp_client_t* client = server->clients[i];
        if (client && !uv_is_closing((uv_handle_t*)&client->tcp_handle)) {
            eligible_count++;
        }
    }

    /* No eligible clients - clean up and return */
    if (eligible_count == 0) {
        uvrpc_free(frame_data);
        uvrpc_free(shared);
        return UVBUS_OK;
    }

    /* Set refcount to number of eligible clients that will share this buffer */
    shared->ref_count = eligible_count;

    /* Send the same shared buffer to every eligible client */
    for (int i = 0; i < server->client_count; i++) {
        uvbus_tcp_client_t* client = server->clients[i];
        if (!client || uv_is_closing((uv_handle_t*)&client->tcp_handle)) {
            continue;
        }

        if (client->tls) {
            /* TLS encrypts its own copy; this client's share of the buffer is
             * done as soon as the write is queued. */
            (void)uvbus_tls_write(client->tls, shared->data, shared->size);
            if (ref_dec(&shared->ref_count) == 0) {
                uvrpc_free(shared->data);
                uvrpc_free(shared);
            }
            continue;
        }

        uv_write_t* req = (uv_write_t*)uvrpc_alloc(sizeof(uv_write_t));
        if (!req) {
            /* Alloc failed - decrement refcount for this skipped client */
            if (ref_dec(&shared->ref_count) == 0) {
                uvrpc_free(shared->data);
                uvrpc_free(shared);
            }
            continue;
        }

        uv_buf_t buf = uv_buf_init((char*)shared->data, shared->size);
        req->data = shared;

        int write_result = uv_write(req, (uv_stream_t*)&client->tcp_handle, &buf, 1, on_broadcast_write);
        if (write_result != 0) {
            uvrpc_free(req);
            /* Decrement refcount for this failed write so the buffer is eventually freed */
            if (ref_dec(&shared->ref_count) == 0) {
                uvrpc_free(shared->data);
                uvrpc_free(shared);
            }
            continue;
        }
    }

    return UVBUS_OK;
}

/* TCP free implementation */
static void tcp_free(void* impl_ptr) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return;
    }

    tcp_disconnect(transport);

    if (transport->address) {
        uvrpc_free(transport->address);
        transport->address = NULL;
    }

    /* Disconnecting closes the handles; the client and server structs they
     * point at are reclaimed by their own close callbacks, not here.
     * Drop the owner's reference; the struct goes when the last one does. A
     * connect still in flight holds a reference of its own, released by
     * on_client_connect, so freeing during a connect attempt defers the
     * destruction instead of pulling it out from under the callback. */
    if (ref_dec(&transport->ref_count) == 0) {
        uvrpc_free(transport);
    }
}

/* Export function to create TCP transport */
uvbus_transport_t* create_tcp_transport(uvbus_transport_type_t type, uv_loop_t* loop) {
    uvbus_transport_t* transport = (uvbus_transport_t*)uvrpc_alloc(sizeof(uvbus_transport_t));
    if (!transport) {
        return NULL;
    }
    
    memset(transport, 0, sizeof(uvbus_transport_t));
    transport->ref_count = 1;
    transport->type = type;
    transport->loop = loop;
    transport->vtable = &tcp_vtable;
    
    /* Set fast path function pointers */
    transport->fast_send = tcp_send;
    transport->fast_send_to = tcp_send_to;
    
    return transport;
}
