/**
 * @file uvbus.c
 * @brief UVBus Transport Abstraction Implementation
 * 
 * Provides a unified abstraction layer for various transport protocols
 * (TCP, UDP, IPC, INPROC) built on top of libuv.
 * 
 * @author UVRPC Team
 * @date 2026
 * @version 1.0
 */

#include "../include/uvbus.h"
#include "uvbus_internal.h"
#include "../include/uvrpc_allocator.h"
#include <string.h>
#include <stdlib.h>
#include <signal.h>

/* Transport creation functions */
extern uvbus_transport_t* create_tcp_transport(uvbus_transport_type_t type, uv_loop_t* loop);
extern uvbus_transport_t* create_ipc_transport(uvbus_transport_type_t type, uv_loop_t* loop);
extern uvbus_transport_t* create_inproc_transport(uvbus_transport_type_t type, uv_loop_t* loop);
extern uvbus_transport_t* create_udp_transport(uvbus_transport_type_t type, uv_loop_t* loop);
extern uvbus_transport_t* create_sameloop_transport(uvbus_transport_type_t type, uv_loop_t* loop);

/* Fast path function for SAMELOOP transport */
extern int sameloop_send(void* impl, const uint8_t* data, size_t size);

/* Implementation */

uvbus_config_t* uvbus_config_new(void) {
    uvbus_config_t* config = (uvbus_config_t*)uvrpc_alloc(sizeof(uvbus_config_t));
    if (!config) {
        return NULL;
    }
    
    memset(config, 0, sizeof(uvbus_config_t));
    
    return config;
}

void uvbus_config_free(uvbus_config_t* config) {
    if (config) {
        uvrpc_free(config);
    }
}

void uvbus_config_set_loop(uvbus_config_t* config, uv_loop_t* loop) {
    if (config) {
        config->loop = loop;
    }
}

void uvbus_config_set_loop_registry(uvbus_config_t* config, uvbus_loop_registry_t* registry) {
    if (config) {
        config->registry = registry;
    }
}

void uvbus_config_set_transport(uvbus_config_t* config, uvbus_transport_type_t transport) {
    if (config) {
        config->transport = transport;
    }
}

void uvbus_config_set_address(uvbus_config_t* config, const char* address) {
    if (config) {
        config->address = address;
    }
}

uvbus_config_t* uvbus_config_set_tls(uvbus_config_t* config, const uvbus_tls_config_t* tls) {
    if (!config) {
        return NULL;
    }
#ifdef UVRPC_ENABLE_TLS
    if (!tls) {
        config->tls_enabled = 0;
        memset(&config->tls, 0, sizeof(config->tls));
        return config;
    }
    config->tls = *tls;
    config->tls_enabled = 1;
    return config;
#else
    (void)tls;
    UVBUS_LOG_ERROR("TLS support is not compiled in (configure with -DUVRPC_ENABLE_TLS=ON)");
    return NULL;
#endif
}

void uvbus_config_set_recv_callback(uvbus_config_t* config, uvbus_recv_callback_t recv_cb, void* ctx) {
    if (config) {
        config->recv_cb = recv_cb;
        config->recv_ctx = ctx;
    }
}

void uvbus_config_set_connect_callback(uvbus_config_t* config, uvbus_connect_callback_t connect_cb, void* ctx) {
    if (config) {
        config->connect_cb = connect_cb;
        config->callback_ctx = ctx;
    }
}

void uvbus_config_set_close_callback(uvbus_config_t* config, uvbus_close_callback_t close_cb, void* ctx) {
    if (config) {
        config->close_cb = close_cb;
        config->callback_ctx = ctx;
    }
}

void uvbus_config_set_error_callback(uvbus_config_t* config, uvbus_error_callback_t error_cb, void* ctx) {
    if (config) {
        config->error_cb = error_cb;
        config->callback_ctx = ctx;
    }
}


void uvbus_set_conn_close_handler(uvbus_t* bus,
                                  void (*handler)(void* client_ctx, void* server_ctx),
                                  void* server_ctx) {
    if (!bus || !bus->transport) {
        return;
    }
    bus->transport->conn_close_cb = handler;
    bus->transport->conn_close_ctx = server_ctx;
}


/* A peer that goes away must not take the process with it.
 *
 * When a server writes a response to a connection the client has just closed,
 * the kernel raises SIGPIPE, whose default action terminates the process. On
 * Linux libuv only sets SO_NOSIGPIPE, which is a macOS socket option, so the
 * signal is delivered as-is. libuv surfaces the same failure as UV_EPIPE on
 * the write callback, which is where a caller can actually respond to it.
 *
 * This is not an exotic ordering. A client timing out, crashing, losing the
 * network, or a load balancer closing an idle connection all land here, and a
 * TCP RPC server that dies because one client hung up is not a server anyone
 * can run.
 *
 * SIGPIPE is process-wide, so this is a side effect on the host application:
 * it can no longer rely on SIGPIPE for its own sockets. The alternative is
 * that creating a TCP transport leaves a handler installed that can kill any
 * process in the program, which is worse. Only the socket transports do this,
 * so an application using just INPROC or SAMELOOP never sees the change.
 */
static void ignore_sigpipe_once(void) {
    /* No "already done" guard. signal() is idempotent, and the guard would be a
     * mutable file-scope variable -- the one thing this library does not have.
     * Paying one syscall per socket transport creation buys that back. */
    signal(SIGPIPE, SIG_IGN);
}

/* True for the transports that can raise SIGPIPE. INPROC and SAMELOOP hand
 * bytes over in process and never touch a socket. */
static int transport_uses_sockets(uvbus_transport_type_t type) {
    return type == UVBUS_TRANSPORT_TCP ||
           type == UVBUS_TRANSPORT_UDP ||
           type == UVBUS_TRANSPORT_IPC;
}
static uvbus_transport_t* create_transport(uvbus_transport_type_t type, uv_loop_t* loop) {
    if (transport_uses_sockets(type)) {
        ignore_sigpipe_once();
    }
    switch (type) {
        case UVBUS_TRANSPORT_TCP:
            return create_tcp_transport(type, loop);
        case UVBUS_TRANSPORT_UDP:
            return create_udp_transport(type, loop);
        case UVBUS_TRANSPORT_IPC:
            return create_ipc_transport(type, loop);
        case UVBUS_TRANSPORT_INPROC:
            return create_inproc_transport(type, loop);
        case UVBUS_TRANSPORT_SAMELOOP:
            return create_sameloop_transport(type, loop);
        default:
            return NULL;
    }
}

uvbus_t* uvbus_server_new(uvbus_config_t* config) {
    if (!config || !config->loop) {
        return NULL;
    }
    
    uvbus_t* bus = (uvbus_t*)uvrpc_alloc(sizeof(uvbus_t));
    if (!bus) {
        return NULL;
    }
    
    memset(bus, 0, sizeof(uvbus_t));
    bus->config = *config;
    bus->is_active = 0;
    
    /* Create transport */
    bus->transport = create_transport(config->transport, config->loop);
    if (!bus->transport) {
        uvrpc_free(bus);
        return NULL;
    }

    bus->transport->parent_bus = bus;
    bus->transport->is_server = 1;
    bus->transport->type = config->transport;
    bus->transport->loop = config->loop;
    bus->transport->registry = config->registry;
    
    if (config->address) {
        bus->transport->address = uvrpc_strdup(config->address);
        if (!bus->transport->address) {
            /* Without the address listen()/connect() would later report
             * INVALID_PARAM; say what actually happened, now. */
            bus->transport->vtable->free(bus->transport);
            uvrpc_free(bus);
            return NULL;
        }
    }
    
    /* Set callbacks */
    bus->transport->recv_cb = config->recv_cb;
    bus->transport->connect_cb = config->connect_cb;
    bus->transport->close_cb = config->close_cb;
    bus->transport->error_cb = config->error_cb;
    bus->transport->recv_ctx = config->recv_ctx;
    bus->transport->callback_ctx = config->callback_ctx;
    
    /* Setup fast path for SAMELOOP transport */
    if (config->transport == UVBUS_TRANSPORT_SAMELOOP) {
        bus->fast_send = sameloop_send;
    }
    
    return bus;
}

uvbus_t* uvbus_client_new(uvbus_config_t* config) {
    if (!config || !config->loop) {
        return NULL;
    }
    
    uvbus_t* bus = (uvbus_t*)uvrpc_alloc(sizeof(uvbus_t));
    if (!bus) {
        return NULL;
    }
    
    memset(bus, 0, sizeof(uvbus_t));
    bus->config = *config;
    bus->is_active = 0;
    
    /* Create transport */
    bus->transport = create_transport(config->transport, config->loop);
    if (!bus->transport) {
        uvrpc_free(bus);
        return NULL;
    }

    bus->transport->parent_bus = bus;
    bus->transport->is_server = 0;
    bus->transport->type = config->transport;
    bus->transport->loop = config->loop;
    bus->transport->registry = config->registry;
    
    if (config->address) {
        bus->transport->address = uvrpc_strdup(config->address);
        if (!bus->transport->address) {
            /* Without the address listen()/connect() would later report
             * INVALID_PARAM; say what actually happened, now. */
            bus->transport->vtable->free(bus->transport);
            uvrpc_free(bus);
            return NULL;
        }
    }
    
    /* Set callbacks */
    bus->transport->recv_cb = config->recv_cb;
    bus->transport->connect_cb = config->connect_cb;
    bus->transport->close_cb = config->close_cb;
    bus->transport->error_cb = config->error_cb;
    bus->transport->recv_ctx = config->recv_ctx;
    bus->transport->callback_ctx = config->callback_ctx;
    
    /* Setup fast path for SAMELOOP transport */
    if (config->transport == UVBUS_TRANSPORT_SAMELOOP) {
        bus->fast_send = sameloop_send;
    }
    
    return bus;
}

/* True once this transport is up: a listening server or a connected client.
 * The two public entry points below use it to stay idempotent -- starting or
 * connecting again would otherwise allocate a second endpoint over the first. */
static int transport_is_up(uvbus_t* bus) {
    return bus && bus->transport && bus->transport->is_connected;
}

uvbus_error_t uvbus_listen(uvbus_t* bus) {
    if (!bus || !bus->transport || !bus->transport->vtable) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (!bus->transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Already listening: uvbus_stop() only closes admission, it does not
     * unbind (the transports have no unbind that keeps the bus). Listening a
     * second time would fail with the address in use, so resume instead. */
    if (transport_is_up(bus)) {
        bus->is_active = 1;
        return UVBUS_OK;
    }
    
    if (bus->transport->vtable->listen) {
        uvbus_error_t result = bus->transport->vtable->listen(bus->transport, bus->transport->address);
        if (result == UVBUS_OK) {
            bus->is_active = 1;
        }
        return result;
    }
    
    return UVBUS_ERROR;
}

void uvbus_stop(uvbus_t* bus) {
    if (!bus) {
        return;
    }
    
    bus->is_active = 0;
}

/* The payload is the one thing about a send that means the same thing on
 * every transport: bytes to hand over, and how many. The target is a
 * different matter -- a client handle on TCP/IPC/INPROC/SAMELOOP, an address
 * on UDP -- so each transport checks that itself, and the ones that build a
 * frame check the payload too. But a caller's arguments enter here, and
 * three of the five slots built a frame straight out of them: memcpy'ing
 * `size` bytes out of a payload that is not there, with no peer connected to
 * stop it early. Checked once, at the door. */
static int uvbus_payload_is_usable(const uint8_t* data, size_t size) {
    return data != NULL && size > 0;
}


uvbus_error_t uvbus_send(uvbus_t* bus, const uint8_t* data, size_t size) {
    if (!bus || !bus->transport || !bus->transport->vtable) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!bus->is_active) {
        return UVBUS_ERROR_NOT_CONNECTED;
    }

    if (!uvbus_payload_is_usable(data, size)) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Fast path for SAMELOOP transport (bypasses vtable) */
    if (bus->fast_send) {
        return bus->fast_send(bus->transport, data, size);
    }

    /* Standard vtable dispatch */
    if (bus->transport->vtable->send) {
        return bus->transport->vtable->send(bus->transport, data, size);
    }

    return UVBUS_ERROR;
}

uvbus_error_t uvbus_send_to(uvbus_t* bus, const uint8_t* data, size_t size, void* client) {
    if (!bus || !bus->transport || !bus->transport->vtable) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (!bus->is_active) {
        return UVBUS_ERROR_NOT_CONNECTED;
    }
    
    if (!uvbus_payload_is_usable(data, size)) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (bus->transport->vtable->send_to) {
        return bus->transport->vtable->send_to(bus->transport, data, size, client);
    }
    
    return UVBUS_ERROR;
}

uvbus_error_t uvbus_broadcast(uvbus_t* bus, const uint8_t* data, size_t size) {
    if (!bus || !bus->transport || !bus->transport->vtable) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (!bus->is_active) {
        return UVBUS_ERROR_NOT_CONNECTED;
    }

    if (!uvbus_payload_is_usable(data, size)) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (bus->transport->vtable->broadcast) {
        return bus->transport->vtable->broadcast(bus->transport, data, size);
    }

    return UVBUS_ERROR_NOT_IMPLEMENTED;
}

uvbus_error_t uvbus_connect(uvbus_t* bus) {
    if (!bus || !bus->transport || !bus->transport->vtable) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (bus->transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Already connected: connecting again would overwrite the transport's
     * connection block and leak the first one -- and every server send would
     * be delivered through both. Idempotent matches what the layer above
     * promises its callers (uvrpc_client_connect returns OK when connected). */
    if (transport_is_up(bus)) {
        return UVBUS_OK;
    }
    
    if (bus->transport->vtable->connect) {
        /* Note: Connection is asynchronous, is_connected will be set in the callback */
        return bus->transport->vtable->connect(bus->transport, bus->transport->address);
    }
    
    return UVBUS_ERROR;
}

/* Dispatcher for the one-shot callback installed by
 * uvbus_connect_with_callback(). It restores the transport's previous pair
 * *before* invoking the caller's callback: the callback may connect again,
 * and that attempt must not see this attempt's pair. */
static void uvbus_connect_once_dispatch(uvbus_error_t status, void* ctx) {
    uvbus_transport_t* transport = (uvbus_transport_t*)ctx;
    uvbus_connect_callback_t cb = transport->connect_once_cb;
    void* user_ctx = transport->connect_once_ctx;

    transport->connect_cb = transport->connect_previous_cb;
    transport->callback_ctx = transport->connect_previous_ctx;
    transport->connect_once_cb = NULL;
    transport->connect_once_ctx = NULL;
    transport->connect_previous_cb = NULL;
    transport->connect_previous_ctx = NULL;

    if (cb) {
        cb(status, user_ctx);
    }
}

uvbus_error_t uvbus_connect_with_callback(uvbus_t* bus, uvbus_connect_callback_t callback, void* ctx) {
    if (!bus || !bus->transport || !bus->transport->vtable) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (bus->transport->is_server) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    uvbus_transport_t* transport = bus->transport;

    /* Two attempts in flight on one bus would fight over the one pair of
     * slots; the earlier callback would be dropped without ever running. */
    if (transport->connect_once_cb) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    /* Override callback for this attempt, remembering what was there before:
     * on a synchronous refusal no callback runs, and the pair must not stay
     * armed for the next connect on this bus to invoke -- its ctx belongs to
     * a call that already returned an error. The dispatcher also restores it
     * after a successful report, so the one-shot stays one-shot. */
    transport->connect_previous_cb = transport->connect_cb;
    transport->connect_previous_ctx = transport->callback_ctx;
    transport->connect_once_cb = callback;
    transport->connect_once_ctx = ctx;
    transport->connect_cb = uvbus_connect_once_dispatch;
    transport->callback_ctx = transport;
    
    uvbus_error_t err = UVBUS_ERROR;
    if (transport->vtable->connect) {
        /* Note: Connection is asynchronous, is_active will be set in the callback */
        err = transport->vtable->connect(transport, transport->address);
    }

    if (err != UVBUS_OK) {
        transport->connect_cb = transport->connect_previous_cb;
        transport->callback_ctx = transport->connect_previous_ctx;
        transport->connect_once_cb = NULL;
        transport->connect_once_ctx = NULL;
        transport->connect_previous_cb = NULL;
        transport->connect_previous_ctx = NULL;
    }
    return err;
}

void uvbus_disconnect(uvbus_t* bus) {
    if (!bus || !bus->transport) {
        return;
    }
    
    bus->is_active = 0;
    bus->transport->is_connected = 0;
    
    if (bus->transport->vtable && bus->transport->vtable->disconnect) {
        bus->transport->vtable->disconnect(bus->transport);
    }
}

uvbus_error_t uvbus_client_send(uvbus_t* bus, const uint8_t* data, size_t size) {
    if (!bus || !bus->transport || !bus->transport->vtable) {
        return UVBUS_ERROR_INVALID_PARAM;
    }
    
    if (!bus->transport->is_connected) {
        return UVBUS_ERROR_NOT_CONNECTED;
    }

    /* This is the fourth public entry into vtable->send. The other three check
     * the payload at the door; without this one, NULL data reaches the framing
     * memcpy in the socket drivers. */
    if (!uvbus_payload_is_usable(data, size)) {
        return UVBUS_ERROR_INVALID_PARAM;
    }

    if (bus->transport->vtable->send) {
        return bus->transport->vtable->send(bus->transport, data, size);
    }
    
    return UVBUS_ERROR;
}

uv_loop_t* uvbus_get_loop(uvbus_t* bus) {
    return bus ? bus->transport->loop : NULL;
}

uvbus_transport_type_t uvbus_get_transport_type(uvbus_t* bus) {
    return bus ? bus->transport->type : UVBUS_TRANSPORT_TCP;
}

const char* uvbus_get_address(uvbus_t* bus) {
    return bus ? bus->transport->address : NULL;
}

int uvbus_is_connected(uvbus_t* bus) {
    return bus ? bus->transport->is_connected : 0;
}

int uvbus_is_server(uvbus_t* bus) {
    return bus ? bus->transport->is_server : 0;
}

void uvbus_free(uvbus_t* bus) {
    if (!bus) {
        return;
    }
    
    /* Stop if active */
    if (bus->is_active) {
        if (bus->transport && bus->transport->is_server) {
            uvbus_stop(bus);
        } else {
            uvbus_disconnect(bus);
        }
    }
    
    /* Free transport */
    if (bus->transport) {
        if (bus->transport->vtable && bus->transport->vtable->free) {
            bus->transport->vtable->free(bus->transport);
        } else {
            if (bus->transport->address) {
                uvrpc_free(bus->transport->address);
            }
            uvrpc_free(bus->transport);
        }
    }
    
    uvrpc_free(bus);
}
