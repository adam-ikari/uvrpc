/**
 * UVBus SAMELOOP Transport Implementation
 * 
 * Low-overhead transport for endpoints on the same uv_loop_t instance.
 *
 * Dispatch is inline: sameloop_send_inline() calls the peer's recv callback
 * directly, so there is no uv_async_t in this file. The original design note
 * said uv_async cut the send->recv->send recursion; that was never implemented,
 * and a handler that answers synchronously still grows the stack. Keep reply
 * chains shallow, or use INPROC when that matters.
 *
 * Design Principles:
 * - No locks (single event loop)
 * - Direct inline callbacks (no libuv handle in the hot path)
 * - Zero-copy (pointer passing)
 * - Minimal overhead
 */

#include "../include/uvbus.h"
#include "../include/uvbus_config.h"
#include "../include/uvrpc_allocator.h"
#include "uvbus_loop_registry.h"
#include <string.h>
#include <stdlib.h>

/* ========================================
 * Data Structures
 * ======================================== */

/* Max clients per sameloop server (fixed-size array, no heap alloc) */
#define SAMELOOP_MAX_CLIENTS 64

/* Server registry entry - stored in the per-loop registry (uvbus_loop_registry_t)
 * so server and client find each other by name with no file-scope global. */
typedef struct sameloop_server {
    char* name;
    uvbus_recv_callback_t recv_cb;
    void* callback_ctx;
    uv_loop_t* loop;
    struct sameloop_server* next;  /* Linked list within the per-loop registry */
    void* server_transport;  /* The uvbus_transport_t that listens, so a
                              * disconnecting client can report back to the
                              * layer above by identity. Alive exactly while
                              * this entry is. */
    void* clients[SAMELOOP_MAX_CLIENTS];  /* Connected client pointers for broadcast */
    int client_count;
} sameloop_server_t;

/* Client endpoint - optimized with direct callback pointers */
typedef struct sameloop_client {
    /* Direct pointers to avoid indirection */
    uvbus_recv_callback_t server_recv_cb;  /* Inlined from server */
    void* server_callback_ctx;              /* Inlined from server */
    uvbus_recv_callback_t recv_cb;
    void* callback_ctx;
    sameloop_server_t* server;  /* Back-pointer: avoids scanning the registry on disconnect */
    void* client_transport;     /* This client's own transport. The same stored-at-connect
                                 * back-pointer INPROC keeps, so that a server going away can
                                 * reach the transport it has to tell. */
    /* A broadcast callback runs inline and may disconnect a client. The
     * snapshot holds one reference per entry so a disconnect from an earlier
     * callback defers the free instead of pulling the block out from under
     * the loop. */
    int dispatch_refs;
    int free_pending;
} sameloop_client_t;

/* Forward declarations */
static sameloop_server_t* find_server(uvbus_loop_registry_t* reg, const char* name);
static void add_server(uvbus_loop_registry_t* reg, sameloop_server_t* server);
static void remove_server(uvbus_loop_registry_t* reg, sameloop_server_t* server);
static int sameloop_broadcast(void* impl_ptr, const uint8_t* data, size_t size);

/* ========================================
 * SAMELOOP Transport Implementation
 * ======================================== */

/* Find server by name in the per-loop registry (no lock: single-threaded). */
static sameloop_server_t* find_server(uvbus_loop_registry_t* reg, const char* name) {
    if (!reg) return NULL;
    sameloop_server_t* server = (sameloop_server_t*)reg->sameloop_servers;
    while (server) {
        if (strcmp(server->name, name) == 0) {
            return server;
        }
        server = server->next;
    }
    return NULL;
}

/* Add server to the per-loop registry (no lock). */
static void add_server(uvbus_loop_registry_t* reg, sameloop_server_t* server) {
    server->next = (sameloop_server_t*)reg->sameloop_servers;
    reg->sameloop_servers = server;
}

/* Remove server from the per-loop registry (no lock). */
static void remove_server(uvbus_loop_registry_t* reg, sameloop_server_t* server) {
    sameloop_server_t** ptr = (sameloop_server_t**)&reg->sameloop_servers;
    while (*ptr) {
        if (*ptr == server) {
            *ptr = server->next;
            server->next = NULL;
            return;
        }
        ptr = &(*ptr)->next;
    }
}

/* Listen - create server endpoint */
static int sameloop_listen(void* impl_ptr, const char* address) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport || !address) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* The registry is supplied by the caller; there is no hidden per-loop or
     * process-wide state to fall back to, so a missing one is a usage error
     * worth naming. */
    if (!transport->registry) {
        UVBUS_LOG_ERROR("sameloop needs a registry: create one with "
                        "uvbus_loop_registry_new() and pass it to every config "
                        "that should see each other via "
                        "uvbus_config_set_loop_registry()");
        return UVBUS_ERROR_INVALID_PARAM;
    }
    uvbus_loop_registry_t* reg = uvbus_loop_registry_retain(transport->registry);
    if (!reg) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Check if server already exists */
    sameloop_server_t* existing = find_server(reg, address);
    if (existing) {
        uvbus_loop_registry_release(transport->registry);
        return UVBUS_ERROR_ALREADY_EXISTS;
    }

    /* Create server */
    sameloop_server_t* server = (sameloop_server_t*)uvrpc_alloc(sizeof(sameloop_server_t));
    if (!server) {
        uvbus_loop_registry_release(transport->registry);
        return UVBUS_ERROR_NO_MEMORY;
    }

    server->name = uvrpc_strdup(address);
    if (!server->name) {
        uvrpc_free(server);
        uvbus_loop_registry_release(transport->registry);
        return UVBUS_ERROR_NO_MEMORY;
    }

    server->recv_cb = transport->recv_cb;
    server->callback_ctx = transport->recv_ctx;
    server->loop = transport->loop;
    server->server_transport = transport;
    server->client_count = 0;
    server->next = NULL;

    /* Add to per-loop registry */
    add_server(reg, server);

    /* Store in transport impl */
    transport->impl.sameloop_server = server;
    transport->is_connected = 1;

    /* Set bus as active */
    if (transport->parent_bus) {
        transport->parent_bus->is_active = 1;
    }

    return UVBUS_OK;
}

/* Connect - create client endpoint */
static int sameloop_connect(void* impl_ptr, const char* address) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport || !address) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Obtain the per-loop registry (retained; released in sameloop_disconnect). */
    uvbus_loop_registry_t* reg = uvbus_loop_registry_retain(transport->registry);
    if (!reg) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Find server in registry */
    sameloop_server_t* server = find_server(reg, address);
    if (!server) {
        uvbus_loop_registry_release(transport->registry);
        return UVBUS_ERROR_NOT_FOUND;
    }

    /* Allocate client inline in transport impl to avoid separate heap allocation */
    transport->impl.sameloop_client = (sameloop_client_t*)uvrpc_alloc(sizeof(sameloop_client_t));
    if (!transport->impl.sameloop_client) {
        uvbus_loop_registry_release(transport->registry);
        return UVBUS_ERROR_NO_MEMORY;
    }

    /* Inline server callbacks to avoid pointer indirection */
    sameloop_client_t* client = (sameloop_client_t*)transport->impl.sameloop_client;
    client->server_recv_cb = server->recv_cb;
    client->server_callback_ctx = server->callback_ctx;
    client->server = server;  /* back-pointer for O(1) unregister on disconnect */
    client->client_transport = transport;  /* so the server can tell us it is gone */

    client->recv_cb = transport->recv_cb;
    client->callback_ctx = transport->recv_ctx;
    client->dispatch_refs = 0;
    client->free_pending = 0;

    /* Register client with server for broadcast support. The capacity check
     * comes before the transport reports a connection: it used to follow the
     * assignment, so a refused connect left is_connected set with no client
     * in the table behind it. */
    if (server->client_count >= SAMELOOP_MAX_CLIENTS) {
        uvrpc_free(client);
        transport->impl.sameloop_client = NULL;
        uvbus_loop_registry_release(transport->registry);
        return UVBUS_ERROR_MAX_CLIENTS;
    }
    transport->is_connected = 1;
    server->clients[server->client_count] = client;
    server->client_count++;

    /* Set bus as active */
    if (transport->parent_bus) {
        transport->parent_bus->is_active = 1;
    }

    /* Call connection callback */
    if (transport->connect_cb) {
        transport->connect_cb(UVBUS_OK, transport->callback_ctx);
    }

    return UVBUS_OK;
}

/* Disconnect - cleanup client */
static void sameloop_disconnect(void* impl_ptr) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) {
        return;
    }

    uvbus_loop_registry_t* reg = transport->registry;

    if (transport->is_server && transport->impl.sameloop_server) {
        sameloop_server_t* server = (sameloop_server_t*)(void*)transport->impl.sameloop_server;
        if (reg) {
            remove_server(reg, server);
        }
        /* Clear the back-pointer on every connected client so a later client
         * disconnect does not dereference this server (which we are about to
         * free). The client transports themselves remain owned by their buses. */
        for (int i = 0; i < server->client_count; i++) {
            sameloop_client_t* client = (sameloop_client_t*)server->clients[i];
            if (client) {
                /* Tell the *client's* transport. The mirror report -- a client
                 * leaving, told to the server -- has always been made from the
                 * client's own disconnect below; nothing made this one, so a
                 * client whose server was freed kept is_connected set and every
                 * later call was handed to sameloop_send() with nowhere to go. */
                uvbus_transport_t* client_transport =
                    (uvbus_transport_t*)client->client_transport;
                if (client_transport) {
                    if (client_transport->conn_close_cb) {
                        client_transport->conn_close_cb(client,
                                                        client_transport->conn_close_ctx);
                    }
                    /* The connection this flag describes is over: without
                     * this, uvbus_is_connected() kept saying yes and
                     * sameloop_send() dropped the frame yet returned UVBUS_OK. */
                    client_transport->is_connected = 0;
                }
                client->server = NULL;
                /* The hot client->server path uses these cached pointers, not
                 * client->server. Clear them too: leaving them aimed at the
                 * server entry we are about to free made a later send call into
                 * freed state even though the back-pointer was NULL. */
                client->server_recv_cb = NULL;
                client->server_callback_ctx = NULL;
            }
            server->clients[i] = NULL;
        }
        server->client_count = 0;
        uvrpc_free(server->name);
        uvrpc_free(server);
        transport->impl.sameloop_server = NULL;
        /* Release the per-loop registry reference taken in listen. */
        uvbus_loop_registry_release(transport->registry);
    } else if (!transport->is_server && transport->impl.sameloop_client) {
        sameloop_client_t* client = (sameloop_client_t*)(void*)transport->impl.sameloop_client;

        /* Unregister client from its server via the back-pointer (no registry scan). */
        sameloop_server_t* server = client->server;
        if (server) {
            /* Report the loss to the layer above by identity, before the
             * entry goes -- the same report the socket transports make from
             * their read callback, and the same reachability argument as on
             * INPROC: client->server is non-NULL exactly while this entry is
             * alive, because the server's own disconnect nulls it on every
             * client before it frees. */
            uvbus_transport_t* server_transport =
                (uvbus_transport_t*)server->server_transport;
            if (server_transport && server_transport->conn_close_cb) {
                server_transport->conn_close_cb(client, server_transport->conn_close_ctx);
            }

            for (int i = 0; i < server->client_count; i++) {
                if (server->clients[i] == client) {
                    /* Swap with last and shrink */
                    server->clients[i] = server->clients[server->client_count - 1];
                    server->client_count--;
                    break;
                }
            }
        }

        /* The client is no longer deliverable. Null the callback before any
         * free: a broadcast snapshot that still holds this block must skip
         * it rather than call into a disconnect half-way done. */
        client->recv_cb = NULL;
        client->server = NULL;
        transport->impl.sameloop_client = NULL;
        /* Release the per-loop registry reference taken in connect. */
        uvbus_loop_registry_release(transport->registry);
        if (client->dispatch_refs > 0) {
            /* A broadcast is still walking its snapshot: it holds a
             * reference and frees the block when the last one is dropped. */
            client->free_pending = 1;
        } else {
            uvrpc_free(client);
        }
    }

    transport->is_connected = 0;
}

/* Send to all connected clients of a server, or client->server for a client.
 * Shared by send() and broadcast(), which are the same operation. */
static int sameloop_send_to_all_clients(uvbus_transport_t* transport, const uint8_t* data, size_t size) {
    if (!transport->is_server || !transport->impl.sameloop_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    sameloop_server_t* server = (sameloop_server_t*)(void*)transport->impl.sameloop_server;

    /* The callbacks run inline and may disconnect clients, which removes them
     * from this array (swap with last) and frees their blocks. Iterate a
     * snapshot and hold one reference per entry, so a disconnect from an
     * earlier callback neither hides a client the loop has not visited nor
     * frees one it still has to visit. Fixed size: the array itself is.
     */
    sameloop_client_t* snapshot[SAMELOOP_MAX_CLIENTS];
    int count = server->client_count;
    if (count > SAMELOOP_MAX_CLIENTS) {
        count = SAMELOOP_MAX_CLIENTS;
    }
    memcpy(snapshot, server->clients, sizeof(snapshot[0]) * count);
    for (int i = 0; i < count; i++) {
        if (snapshot[i]) {
            snapshot[i]->dispatch_refs++;
        }
    }

    for (int i = 0; i < count; i++) {
        sameloop_client_t* client = snapshot[i];
        if (client && client->recv_cb) {
            client->recv_cb(data, size, client->callback_ctx, client->callback_ctx);
        }
    }

    for (int i = 0; i < count; i++) {
        sameloop_client_t* client = snapshot[i];
        if (!client) {
            continue;
        }
        client->dispatch_refs--;
        if (client->dispatch_refs == 0 && client->free_pending) {
            client->free_pending = 0;
            uvrpc_free(client);
        }
    }
    return UVBUS_OK;
}

/* Send - client to server (inline dispatch for performance)
 *
 * A server sending means "to every one of its clients", which is what
 * broadcast() does and what the INPROC transport already does for send(). Only
 * the client direction is inlined hot: a server bus has no sameloop_client, so
 * taking the fast path unconditionally dereferenced NULL -- the two in-process
 * transports disagreed about the same call, and the disagreement was a
 * segfault. */
__attribute__((hot, always_inline)) static inline int sameloop_send_inline(void* impl_ptr, const uint8_t* data, size_t size) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;

    if (__builtin_expect(!!transport->is_server, 0)) {
        return sameloop_send_to_all_clients(transport, data, size);
    }

    /* Fast path - client send (most common case) */
    if (__builtin_expect(!!transport->is_connected, 1)) {
        /* Prefetch client data to reduce cache miss */
        sameloop_client_t* client = (sameloop_client_t*)transport->impl.sameloop_client;
        if (__builtin_expect(!!client, 0)) {
            __builtin_prefetch(client);
            __builtin_prefetch(&client->server_recv_cb);

            /* Direct callback - minimize indirection. A server is allowed to
             * have no recv callback; calling a NULL fn pointer here was a
             * reachable segfault on the cheapest possible configuration. */
            if (client->server_recv_cb) {
                client->server_recv_cb(data, size, client, client->server_callback_ctx);
            }

            return UVBUS_OK;
        }
    }

    return UVBUS_ERROR_NOT_CONNECTED;
}

/* Wrapper function for non-inlined calls */
__attribute__((hot)) int sameloop_send(void* impl_ptr, const uint8_t* data, size_t size) {
    return sameloop_send_inline(impl_ptr, data, size);
}

/* Send to specific client - from server to client */
__attribute__((hot, always_inline)) static inline int sameloop_send_to_inline(void* impl_ptr, const uint8_t* data, size_t size, void* target) {
    (void)impl_ptr;  /* Client context (target) carries everything needed */
    sameloop_client_t* client = (sameloop_client_t*)target;

    /* Check the target before touching it. uvbus_send_to() hands its client
     * argument down to the transport untouched, so it is this slot's job --
     * and every other transport's send_to makes the same check (tcp, ipc and
     * udp reject an empty target, inproc additionally rejects a client that
     * has gone inactive). This one used to go straight to a prefetch of the
     * target's fields, so a caller with nothing to send to dereferenced NULL
     * instead of getting an error back. */
    if (!client || !client->recv_cb) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Prefetch callback pointers */
    __builtin_prefetch(&client->recv_cb);
    __builtin_prefetch(&client->callback_ctx);

    /* Direct callback - minimize overhead */
    client->recv_cb(data, size, client->callback_ctx, client->callback_ctx);

    return UVBUS_OK;
}

/* Wrapper function for non-inlined calls */
__attribute__((hot)) static int sameloop_send_to(void* impl_ptr, const uint8_t* data, size_t size, void* target) {
    return sameloop_send_to_inline(impl_ptr, data, size, target);
}

/* Broadcast - direct call to all connected clients' recv_cb, zero overhead */
__attribute__((hot)) static int sameloop_broadcast(void* impl_ptr, const uint8_t* data, size_t size) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport || !data || size == 0) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    return sameloop_send_to_all_clients(transport, data, size);
}

/* Free implementation */
static void sameloop_free(void* impl_ptr) {
    uvbus_transport_t* transport = (uvbus_transport_t*)impl_ptr;
    if (!transport) return;
    /* Disconnect unconditionally so the per-loop registry reference and any
     * registered server/client entries are released even if the bus was never
     * marked active. sameloop_disconnect is a no-op when impl is NULL. */
    sameloop_disconnect(transport);

    if (transport->address) {
        uvrpc_free(transport->address);
    }
    uvrpc_free(transport);
}

/* Virtual function table */
static const uvbus_transport_vtable_t sameloop_vtable = {
    .listen = sameloop_listen,
    .connect = sameloop_connect,
    .disconnect = sameloop_disconnect,
    .send = sameloop_send,
    .send_to = sameloop_send_to,
    .broadcast = sameloop_broadcast,
    .free = sameloop_free
};

/* ========================================
 * Transport Factory
 * ======================================== */

/* Create SAMELOOP transport */
uvbus_transport_t* create_sameloop_transport(uvbus_transport_type_t type, uv_loop_t* loop) {
    uvbus_transport_t* transport = (uvbus_transport_t*)uvrpc_alloc(sizeof(uvbus_transport_t));
    if (!transport) {
        return NULL;
    }
    
    memset(transport, 0, sizeof(uvbus_transport_t));
    transport->type = type;
    transport->loop = loop;
    transport->vtable = &sameloop_vtable;
    
    /* Set fast path function pointers */
    transport->fast_send = sameloop_send;
    transport->fast_send_to = sameloop_send_to;
    
    return transport;
}
