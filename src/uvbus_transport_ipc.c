/**
 * UVBus IPC Transport Implementation (Unix Domain Sockets)
 */

#include "../include/uvbus.h"
#include "../include/uvbus_config.h"
#include "../include/uvrpc_allocator.h"
#include "uvbus_frame.h"
#include <string.h>
#include <stdlib.h>
#include <stddef.h> /* offsetof */
#include <unistd.h>
#include <stdint.h>

/* UVBUS_LOG / UVBUS_LOG_DEBUG / UVBUS_LOG_ERROR are provided by uvbus.h */

/* Refcount helper for broadcast buffer (single-threaded event loop) */
static int ref_inc(int* ref_count) {
    return ++(*ref_count);
}

static int ref_dec(int* ref_count) {
    return --(*ref_count);
}

/* Shared broadcast buffer with refcount */
typedef struct {
    uint8_t* data;      /* Frame data (4-byte length prefix + payload) */
    size_t size;        /* Total frame size */
    int ref_count;      /* Refcount for shared broadcast buffer, starts at eligible_count */
} ipc_broadcast_buf_t;

/* Broadcast write callback - decrements shared refcount */
static void on_ipc_broadcast_write(uv_write_t* req, int status) {
    if (status != 0) {
        UVBUS_LOG_ERROR("IPC broadcast write failed: %s", uv_strerror(status));
    }

    ipc_broadcast_buf_t* shared = (ipc_broadcast_buf_t*)req->data;
    if (shared && ref_dec(&shared->ref_count) == 0) {
        /* Last write completed - free shared buffer and frame data */
        uvrpc_free(shared->data);
        uvrpc_free(shared);
    }
    uvrpc_free(req);
}

/* Forward declarations */
typedef struct uvbus_ipc_client uvbus_ipc_client_t;
typedef struct uvbus_ipc_server uvbus_ipc_server_t;

/* IPC client structure */
/* IPC client structure - optimized for cache locality */
struct uvbus_ipc_client {
    /* Frequently accessed fields - grouped together */
    int is_connected;
    size_t read_pos;
    /* Nonzero while the RPC layer dispatches from this block. That dispatch
     * can run the loop, and a disconnect processed inside it must not close
     * (and later free) the block this frame is still reading. */
    int in_dispatch;
    int close_pending;
    
    /* Pointer fields */
    char* socket_path;
    void* parent_transport;
    
    /* LibUV handles - kept together at end */
    uv_pipe_t pipe_handle;
    uv_connect_t connect_req;
    
    /* Large buffer - placed at end to improve cache locality for small fields */
    /* A legal frame is up to 64 KB plus its 4-byte prefix, and libuv hands us
     * one 64 KB chunk at a time. A 64 KB buffer could not hold an incomplete
     * frame and the next chunk: the overflow branch dropped both silently. */
    uint8_t read_buffer[262144];
};

/* IPC server structure - optimized for cache locality */
struct uvbus_ipc_server {
    /* Frequently accessed fields - grouped together */
    int is_listening;
    int client_count;
    int client_capacity;
    
    /* Pointer fields */
    char* socket_path;
    uvbus_ipc_client_t** clients;
    void* parent_transport;
    
    /* LibUV handle - kept at end */
    uv_pipe_t listen_pipe;
};

/* ============================================================================
 * Close callbacks
 *
 * The pipe handle lives *inside* these structs, and uv_close() only queues the
 * close: libuv goes on pointing at the handle until a later loop turn has
 * actually run it. Every one of the six call sites below freed the struct
 * immediately after queueing, handing back memory libuv was still going to
 * walk. It reads it without complaint -- on the turn after uvrpc_client_free()
 * uv__stream_destroy() touches the 64KB IPC client block (65,928 bytes) and
 * uv__drain() touches the server block (304 bytes) -- and nothing observable
 * goes wrong, because that memory is still mapped and unclaimed. The normal
 * teardown paths in the TCP and UDP transports already pass callbacks; these
 * are the sites that passed NULL.
 *
 * The owner is recovered by offset rather than through handle->data: the listen
 * handle carries the transport there, because on_server_connection() reads it,
 * and repointing it would hand that callback a server where it expects a
 * transport.
 * ============================================================================ */

static void on_ipc_client_closed(uv_handle_t* handle) {
    uvbus_ipc_client_t* client = (uvbus_ipc_client_t*)
        ((char*)handle - offsetof(uvbus_ipc_client_t, pipe_handle));

    /* socket_path belongs to the client-side struct only: an accepted
     * connection is zeroed and owns no path. */
    if (client->socket_path) {
        uvrpc_free(client->socket_path);
    }
    uvrpc_free(client);
}

static void on_ipc_listen_closed(uv_handle_t* handle) {
    uvbus_ipc_server_t* server = (uvbus_ipc_server_t*)
        ((char*)handle - offsetof(uvbus_ipc_server_t, listen_pipe));

    if (server->socket_path) {
        uvrpc_free(server->socket_path);
    }
    if (server->clients) {
        uvrpc_free(server->clients);
    }
    uvrpc_free(server);
}

/* Parse address */
static int parse_ipc_address(const char* address, char** socket_path) {
    if (!address || !socket_path) {
        return -1;
    }
    
    /* Skip protocol prefix */
    const char* path_start = address;
    if (strncmp(address, "ipc://", 6) == 0) {
        path_start += 6;
    }
    
    *socket_path = (char*)uvrpc_alloc(strlen(path_start) + 1);
    if (!*socket_path) {
        return -1;
    }
    strcpy(*socket_path, path_start);
    
    return 0;
}

/*
 * An accepted IPC connection is going away: report it, then take it out of the
 * server's table before its block is released.
 *
 * Same shape and same reasoning as tcp_forget_client. on_client_read holds the
 * transport, so this is the only safe moment to reach the server through
 * parent_transport -- by the time on_ipc_client_closed runs, ipc_free may have
 * released it -- and the table has to be pruned before the block goes, or the
 * next broadcast dereferences memory nobody owns. Compact rather than leaving a
 * hole: the broadcast and shutdown loops index clients[] directly.
 */
static void ipc_forget_client(uvbus_transport_t* transport, uvbus_ipc_client_t* client) {
    uvbus_ipc_server_t* server;

    if (transport && transport->conn_close_cb) {
        transport->conn_close_cb(client, transport->conn_close_ctx);
    }

    if (!transport || !transport->is_server) {
        return;
    }

    server = (uvbus_ipc_server_t*)transport->impl.ipc_server;
    if (!server || !server->clients) {
        return;
    }

    for (int i = 0; i < server->client_count; i++) {
        if (server->clients[i] != client) {
            continue;
        }
        memmove(&server->clients[i],
                &server->clients[i + 1],
                (size_t)(server->client_count - i - 1) * sizeof(uvbus_ipc_client_t*));
        server->client_count--;
        return;
    }
}

/* Client read callback */
static void on_client_read(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
    if (!stream) return;

    /* Get client from stream data (pipe_handle.data should point to client, not transport) */
    uvbus_ipc_client_t* client = (uvbus_ipc_client_t*)stream->data;
    if (!client) {
        uvrpc_free(buf->base);
        return;
    }

    uvbus_transport_t* transport = (uvbus_transport_t*)client->parent_transport;
    if (!transport) {
        uvrpc_free(buf->base);
        return;
    }

    if (nread < 0) {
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

        /* Report on both sides, for the same reason as on the TCP transport:
         * ipc_forget_client() fires the notification before its own is_server
         * guard, and the client's bus needs to hear that its server is gone. */
        ipc_forget_client(transport, client);

        /* The teardown stays server-side: on_client_read also serves the
         * client's own connection, whose block belongs to uvrpc_client and is
         * closed and released by it. */
        if (transport->is_server) {
            /* The peer is gone. Reporting it was all this used to do -- no
             * close, no removal from the table, no word to the layer above --
             * so the connection stayed counted, and stayed counted for good. */
            if (client->in_dispatch) {
                /* Closed at the end of the dispatch; this frame still owns
                 * the block. */
                client->close_pending = 1;
                return;
            }
            client->parent_transport = NULL;
            uv_close((uv_handle_t*)&client->pipe_handle, on_ipc_client_closed);
        } else {
            /* The peer closed our connection. Clear the flag the send path
             * reads, or the next send is written into a half-closed pipe and
             * reported as UVBUS_OK. */
            transport->is_connected = 0;
        }
        return;
    }

    if (nread > 0) {
        /* Add data to client's read buffer */
        if (client->read_pos + nread <= sizeof(client->read_buffer)) {
            memcpy(client->read_buffer + client->read_pos, buf->base, nread);
            client->read_pos += nread;
        } else {
            /* Buffer overflow detected - close connection to prevent attacks.
             * Resetting instead was worse than dropping the bytes: a stream
             * cannot resynchronize after a partial frame is lost, so every
             * later frame was misparsed, the connection never closed, and the
             * client stayed counted on the server ledger for good. */
            UVBUS_LOG_ERROR("Buffer overflow detected: read_pos=%zu, nread=%zd, buffer_size=%zu",  /* cppcheck-suppress invalidPrintfArgType_sint */
                    client->read_pos, nread, sizeof(client->read_buffer));
            uvrpc_free(buf->base);
            /* Same bookkeeping as every other close (see on_client_read's
             * nread<0 path): tell the layer above and take the client out of
             * the server's table before the block can be released. */
            ipc_forget_client(transport, client);
            if (!transport->is_server) {
                /* The block belongs to uvrpc_client, which closes it; stop
                 * reading and clear the flag the send path checks. */
                uv_read_stop((uv_stream_t*)&client->pipe_handle);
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
            if (!uv_is_closing((uv_handle_t*)&client->pipe_handle)) {
                uv_close((uv_handle_t*)&client->pipe_handle, on_ipc_client_closed);
            }
            return;
        }

        /* Re-entered from a read callback that ran inside a dispatch: the
         * outer loop drains what was just buffered, and processing it here
         * would dispatch the same frame twice. */
        if (client->in_dispatch) {
            uvrpc_free(buf->base);
            return;
        }

        /* Process complete frames */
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
                     * discarded every frame already buffered behind this one
                     * and, when the buffer ended mid-frame, left the parser at
                     * an offset that can never realign. Drop exactly this
                     * frame. */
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
                    /* A disconnect was processed during the dispatch; close
                     * now that this frame is done with the block. */
                    client->close_pending = 0;
                    client->parent_transport = NULL;
                    uv_close((uv_handle_t*)&client->pipe_handle,
                             on_ipc_client_closed);
                    uvrpc_free(buf->base);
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

/* Client connect callback */
static void on_client_connect(uv_connect_t* req, int status) {
    uvbus_transport_t* transport = (uvbus_transport_t*)req->data;

    /* Drop the reference ipc_connect took. If the application released the
     * transport while the attempt was in flight, this is the last one. */
    int last_ref = (ref_dec(&transport->ref_count) == 0);

    UVBUS_LOG("IPC client connect callback: status=%d, callback_ctx=%p",
              status, (void*)transport->callback_ctx);
    fflush(stderr);

    if (status == 0) {
        /* Start reading before claiming the connection works -- and note that
         * client used to be dereferenced with no NULL check, unlike TCP's
         * equivalent. A failed uv_read_start leaves a connection that will
         * never read: the caller would be handed a client reporting itself
         * connected that answers nothing. Report it as a failed connect
         * instead, and only mark the transport connected once reading has
         * actually started. Not an early return: last_ref still has to run. */
        uvbus_ipc_client_t* client = (uvbus_ipc_client_t*)transport->impl.ipc_client;
        int read_err = client
            ? uv_read_start((uv_stream_t*)&client->pipe_handle,
                            on_client_alloc, on_client_read)
            : UV_ENOMEM;

        if (read_err != 0) {
            UVBUS_LOG_ERROR("Failed to start reading: %s", uv_strerror(read_err));
            if (transport->connect_cb) {
                transport->connect_cb(UVBUS_ERROR_IO, transport->callback_ctx);
            }
        } else {
            transport->is_connected = 1;

            /* Set bus as active */
            if (transport->parent_bus) {
                transport->parent_bus->is_active = 1;
            }

            if (transport->connect_cb) {
                UVBUS_LOG("Calling connect_cb with UVBUS_OK");
                transport->connect_cb(UVBUS_OK, transport->callback_ctx);
            } else {
                UVBUS_LOG("ERROR: connect_cb is NULL!");
            }
        }
    } else {
        UVBUS_LOG("ERROR: IPC connection failed with status=%d (%s)", status, uv_strerror(status));
        if (transport->connect_cb) {
            transport->connect_cb(UVBUS_ERROR_IO, transport->callback_ctx);
        }
    }

    if (last_ref) {
        uvrpc_free(transport);
    }
}


/* Server connection callback */
static void on_server_connection(uv_stream_t* server, int status) {
    uvbus_transport_t* transport = (uvbus_transport_t*)server->data;

    if (status < 0) {
        if (transport->error_cb) {
            transport->error_cb(UVBUS_ERROR_IO, uv_strerror(status), transport->callback_ctx);
        }
        return;
    }

    uvbus_ipc_server_t* ipc_server = (uvbus_ipc_server_t*)transport->impl.ipc_server;

    /* Create new client connection */
    uvbus_ipc_client_t* client = (uvbus_ipc_client_t*)uvrpc_alloc(sizeof(uvbus_ipc_client_t));
    if (!client) {
        return;
    }

    memset(client, 0, sizeof(uvbus_ipc_client_t));

    /* Initialize pipe handle */
    uv_pipe_init(transport->loop, &client->pipe_handle, 0);
    client->pipe_handle.data = client;

    /* Accept connection */
    if (uv_accept(server, (uv_stream_t*)&client->pipe_handle) == 0) {
        /* Add to client list. Grow through a temporary and check it: the old
         * table was assigned from realloc directly, so a failed grow leaked it
         * and left NULL in its place, which the very next line stored through.
         * Mirrors the TCP transport, which closes the fresh handle and returns
         * instead. */
        if (ipc_server->client_count >= ipc_server->client_capacity) {
            int new_capacity = ipc_server->client_capacity * 2;
            uvbus_ipc_client_t** new_clients = (uvbus_ipc_client_t**)uvrpc_realloc(
                ipc_server->clients,
                sizeof(uvbus_ipc_client_t*) * new_capacity
            );
            if (!new_clients) {
                /* The handle is inside this block, so the block goes with the
                 * close. */
                uv_close((uv_handle_t*)&client->pipe_handle, on_ipc_client_closed);
                return;
            }
            ipc_server->clients = new_clients;
            ipc_server->client_capacity = new_capacity;
        }

        ipc_server->clients[ipc_server->client_count++] = client;

        /* Set parent reference */
        client->parent_transport = transport;

        /* Start reading */
        if (uv_read_start((uv_stream_t*)&client->pipe_handle, on_client_alloc, on_client_read) != 0) {
            /* Failed to start reading, remove from list and close. The TCP
             * transport already did this; IPC left the entry in the table with
             * a handle that would never read, so the peer sat in the list
             * counted and unreachable. */
            ipc_server->client_count--;
            uv_close((uv_handle_t*)&client->pipe_handle, on_ipc_client_closed);
        }
    } else {
        /* uv_close() only queues: this block goes with the callback. */
        uv_close((uv_handle_t*)&client->pipe_handle, on_ipc_client_closed);
    }
}

/* Write callback */
static void on_write(uv_write_t* req, int status) {
    (void)status;  /* Write errors are reported via the recv/error callbacks */
    uvrpc_free(req->data);
    uvrpc_free(req);
}

/* IPC vtable functions */
static int ipc_listen(void* impl_ptr, const char* address);
static int ipc_connect(void* impl_ptr, const char* address);
static void ipc_disconnect(void* impl_ptr);
static int ipc_send(void* impl_ptr, const uint8_t* data, size_t size);
static int ipc_send_to(void* impl_ptr, const uint8_t* data, size_t size, void* target);
static int ipc_broadcast(void* impl_ptr, const uint8_t* data, size_t size);
static void ipc_free(void* impl_ptr);

/* Global vtable for IPC */
static const uvbus_transport_vtable_t ipc_vtable = {
    .listen = ipc_listen,
    .connect = ipc_connect,
    .disconnect = ipc_disconnect,
    .send = ipc_send,
    .send_to = ipc_send_to,
    .broadcast = ipc_broadcast,
    .free = ipc_free
};

/* IPC listen implementation */
static int ipc_listen(void* impl_ptr, const char* address) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (!transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    /* Parse address */
    char* socket_path = NULL;
    if (parse_ipc_address(address, &socket_path) != 0) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    /* Remove stale socket file if exists */
    unlink(socket_path);
    
    /* Create server */
    uvbus_ipc_server_t* server = (uvbus_ipc_server_t*)uvrpc_alloc(sizeof(uvbus_ipc_server_t));
    if (!server) {
        uvrpc_free(socket_path);
        return UVBUS_ERROR_NO_MEMORY;
    }
    
    memset(server, 0, sizeof(uvbus_ipc_server_t));
    server->socket_path = socket_path;
    server->parent_transport = transport;
    server->clients = (uvbus_ipc_client_t**)uvrpc_alloc(sizeof(uvbus_ipc_client_t*) * UVBUS_INITIAL_CLIENT_CAPACITY);
    if (!server->clients) {
        uvrpc_free(socket_path);
        uvrpc_free(server);
        return UVBUS_ERROR_NO_MEMORY;
    }
    server->client_capacity = UVBUS_INITIAL_CLIENT_CAPACITY;
    server->client_count = 0;
    
    /* Initialize pipe handle */
    uv_pipe_init(transport->loop, &server->listen_pipe, 0);
    server->listen_pipe.data = transport;
    
    /* Bind to socket path */
    int bind_result = uv_pipe_bind(&server->listen_pipe, socket_path);
    if (bind_result != 0) {
        UVBUS_LOG_ERROR("Bind failed: %s", uv_strerror(bind_result));
        /* The listen pipe is inside the server block, so the block goes with
         * the close rather than now. */
        uv_close((uv_handle_t*)&server->listen_pipe, on_ipc_listen_closed);
        return UVBUS_ERROR_IO;
    }
    
    /* Listen */
    int listen_result = uv_listen((uv_stream_t*)&server->listen_pipe, 128, on_server_connection);
    if (listen_result != 0) {
        UVBUS_LOG_ERROR("Listen failed: %s", uv_strerror(listen_result));
        uv_close((uv_handle_t*)&server->listen_pipe, on_ipc_listen_closed);
        return UVBUS_ERROR_IO;
    }
    
    server->is_listening = 1;
    transport->is_connected = 1;
    transport->impl.ipc_server = (void*)server;
    
    /* Set bus as active - server is ready to accept connections */
    if (transport->parent_bus) {
        transport->parent_bus->is_active = 1;
    }
    
    return UVBUS_OK;
}

/* IPC connect implementation */
static int ipc_connect(void* impl_ptr, const char* address) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Parse address */
    char* socket_path = NULL;
    if (parse_ipc_address(address, &socket_path) != 0) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Create client */
    uvbus_ipc_client_t* client = (uvbus_ipc_client_t*)uvrpc_alloc(sizeof(uvbus_ipc_client_t));
    if (!client) {
        uvrpc_free(socket_path);
        return UVBUS_ERROR_NO_MEMORY;
    }

    memset(client, 0, sizeof(uvbus_ipc_client_t));
    client->socket_path = socket_path;
    client->parent_transport = transport;

    /* Initialize pipe handle */
    uv_pipe_init(transport->loop, &client->pipe_handle, 0);
    client->pipe_handle.data = client;

    /* Connect */
    transport->impl.ipc_client = (void*)client;
    client->connect_req.data = transport;

    UVBUS_LOG("IPC client connecting to %s", socket_path);

    /* Hold the transport for as long as the request can still fire: the
     * callback reads req->data, so releasing it before the attempt completes
     * leaves the callback dereferencing freed memory. */
    ref_inc(&transport->ref_count);

    uv_pipe_connect(&client->connect_req, &client->pipe_handle,
                    socket_path, on_client_connect);

    return UVBUS_OK;
}

/* IPC disconnect implementation */
static void ipc_disconnect(void* impl_ptr) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return;
    }
    
    if (transport->is_server && transport->impl.ipc_server) {
        uvbus_ipc_server_t* server = (uvbus_ipc_server_t*)transport->impl.ipc_server;
        /* Close all client connections. Each accepted client carries a pipe
         * inside its own block, so the free has to ride the close. */
        for (int i = 0; i < server->client_count; i++) {
            if (server->clients[i]) {
                uv_close((uv_handle_t*)&server->clients[i]->pipe_handle,
                         on_ipc_client_closed);
            }
        }
        /* The array holds no handle, so it can go now -- and it has to be
         * cleared rather than left dangling, because on_ipc_listen_closed()
         * frees whatever it finds here. */
        uvrpc_free(server->clients);
        server->clients = NULL;

        /* Close listen handle; the server block goes with it. */
        uv_close((uv_handle_t*)&server->listen_pipe, on_ipc_listen_closed);

        /* Remove socket file, while the path is still ours to read. */
        unlink(server->socket_path);

        transport->impl.ipc_server = NULL;
    } else if (!transport->is_server && transport->impl.ipc_client) {
        uvbus_ipc_client_t* client = (uvbus_ipc_client_t*)transport->impl.ipc_client;
        /* Close client connection; socket_path and the block follow the close. */
        uv_close((uv_handle_t*)&client->pipe_handle, on_ipc_client_closed);
        transport->impl.ipc_client = NULL;
    }
    
    transport->is_connected = 0;
}

/* IPC send implementation */
static int ipc_send(void* impl_ptr, const uint8_t* data, size_t size) {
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
        uvbus_ipc_server_t* server = (uvbus_ipc_server_t*)transport->impl.ipc_server;
        /* Broadcast to all clients */
        for (int i = 0; i < server->client_count; i++) {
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

            /* Same as the TCP broadcast: a request libuv declines to queue
             * never reaches on_write, so nothing would free these. */
            if (uv_write(req, (uv_stream_t*)&server->clients[i]->pipe_handle,
                         &buf, 1, on_write) != 0) {
                uvrpc_free(data_copy);
                uvrpc_free(req);
            }
        }
    } else {
        uvbus_ipc_client_t* client = (uvbus_ipc_client_t*)transport->impl.ipc_client;
        /* Send to server */
        uv_write_t* req = (uv_write_t*)uvrpc_alloc(sizeof(uv_write_t));
        if (!req) {
            uvrpc_free(frame_data);
            return UVBUS_ERROR_NO_MEMORY;
        }

        uv_buf_t buf = uv_buf_init((char*)frame_data, total_size);
        req->data = frame_data;

        int write_result = uv_write(req, (uv_stream_t*)&client->pipe_handle,
                                    &buf, 1, on_write);
        if (write_result != 0) {
            uvrpc_free(frame_data);
            uvrpc_free(req);
            /* Same mapping as tcp_send(): UV_ENOBUFS is backpressure, which the
             * RPC layer turns into UVRPC_ERROR_TRANSPORT_BUSY. Returning plain
             * IO here made callers that handle busy never see it on IPC. */
            if (write_result == UV_ENOBUFS) {
                return UVBUS_ERROR_BUFFER_FULL;
            }
            return UVBUS_ERROR_IO;
        }

        /* frame_data is owned by the write request from here on. Return before
         * the server branch's template cleanup at the end of the function. */
        return UVBUS_OK;
    }

    /* The server branch copies frame_data into a per-client buffer and hands
     * only the copy to libuv. The template is not owned by a write request. */
    uvrpc_free(frame_data);
    return UVBUS_OK;
}

/* IPC send to specific client implementation */
static int ipc_send_to(void* impl_ptr, const uint8_t* data, size_t size, void* target) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        UVBUS_LOG_ERROR("ipc_send_to: transport is NULL");
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!transport->is_server) {
        UVBUS_LOG_ERROR("ipc_send_to: not in server mode");
        return UVBUS_ERROR_INVALID_PARAM;
    }

    uvbus_ipc_client_t* client = (uvbus_ipc_client_t*)target;
    if (!client) {
        UVBUS_LOG_ERROR("ipc_send_to: client is NULL");
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Check if pipe handle is closing or closed */
    if (uv_is_closing((uv_handle_t*)&client->pipe_handle)) {
        UVBUS_LOG_ERROR("ipc_send_to: pipe handle is closing");
        return UVBUS_ERROR_NOT_CONNECTED;
    }

    /* Allocate buffer with 4-byte frame length prefix */
    size_t total_size = 4 + size;
    uint8_t* frame_data = (uint8_t*)uvrpc_alloc(total_size);
    if (!frame_data) {
        UVBUS_LOG_ERROR("ipc_send_to: failed to allocate %zu bytes", total_size);
        return UVBUS_ERROR_NO_MEMORY;
    }

    /* Big-endian 4-byte prefix + payload; see uvbus_frame.h. */
    uvbus_frame_write(frame_data, data, size);

    uv_write_t* req = (uv_write_t*)uvrpc_alloc(sizeof(uv_write_t));
    if (!req) {
        uvrpc_free(frame_data);
        UVBUS_LOG_ERROR("ipc_send_to: failed to allocate write request");
        return UVBUS_ERROR_NO_MEMORY;
    }

    uv_buf_t buf = uv_buf_init((char*)frame_data, total_size);
    req->data = frame_data;

    int write_result = uv_write(req, (uv_stream_t*)&client->pipe_handle, &buf, 1, on_write);
    if (write_result != 0) {
        UVBUS_LOG_ERROR("ipc_send_to: uv_write failed with error %d (%s)", write_result, uv_strerror(write_result));
        uvrpc_free(frame_data);
        uvrpc_free(req);
        if (write_result == UV_ENOBUFS) {
            return UVBUS_ERROR_BUFFER_FULL;
        }
        return UVBUS_ERROR_IO;
    }

    return UVBUS_OK;
}

/* IPC broadcast implementation - shared buffer with refcount */
static int ipc_broadcast(void* impl_ptr, const uint8_t* data, size_t size) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!data || size == 0) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!transport->is_connected) {
        return UVBUS_ERROR_NOT_CONNECTED;
    }

    uvbus_ipc_server_t* server = (uvbus_ipc_server_t*)transport->impl.ipc_server;
    if (!server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* No clients - nothing to do */
    if (server->client_count == 0) {
        return UVBUS_OK;
    }

    /* Count eligible clients (non-NULL, not closing) */
    int eligible_count = 0;
    for (int i = 0; i < server->client_count; i++) {
        uvbus_ipc_client_t* client = server->clients[i];
        if (client && !uv_is_closing((uv_handle_t*)&client->pipe_handle)) {
            eligible_count++;
        }
    }

    /* No eligible clients - nothing to do */
    if (eligible_count == 0) {
        return UVBUS_OK;
    }

    /* Allocate shared broadcast buffer */
    ipc_broadcast_buf_t* shared = (ipc_broadcast_buf_t*)uvrpc_alloc(sizeof(ipc_broadcast_buf_t));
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
    shared->ref_count = eligible_count;

    /* Send the same shared buffer to every eligible client */
    for (int i = 0; i < server->client_count; i++) {
        uvbus_ipc_client_t* client = server->clients[i];
        if (!client || uv_is_closing((uv_handle_t*)&client->pipe_handle)) {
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

        int write_result = uv_write(req, (uv_stream_t*)&client->pipe_handle, &buf, 1, on_ipc_broadcast_write);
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

/* IPC free implementation */
static void ipc_free(void* impl_ptr) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return;
    }
    
    ipc_disconnect(transport);
    
    if (transport->address) {
        uvrpc_free(transport->address);
    }
    
    /* Drop the owner's reference; the struct goes when the last one does. A
     * connect still in flight holds a reference of its own, released by
     * on_client_connect. */
    if (ref_dec(&transport->ref_count) == 0) {
        uvrpc_free(transport);
    }
}

/* Export function to create IPC transport */
uvbus_transport_t* create_ipc_transport(uvbus_transport_type_t type, uv_loop_t* loop) {
    uvbus_transport_t* transport = (uvbus_transport_t*)uvrpc_alloc(sizeof(uvbus_transport_t));
    if (!transport) {
        return NULL;
    }
    
    memset(transport, 0, sizeof(uvbus_transport_t));
    transport->ref_count = 1;
    transport->type = type;
    transport->loop = loop;
    transport->vtable = &ipc_vtable;
    
    return transport;
}
