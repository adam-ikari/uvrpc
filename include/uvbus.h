/**
 * @file uvbus.h
 * @brief UVBus - Universal Bus for libuv-based Communication
 * 
 * A unified abstraction layer for various transport protocols (TCP, UDP, IPC, INPROC)
 * Built on top of libuv event loop for non-blocking I/O.
 * 
 * Design Philosophy:
 * - Zero-copy where possible
 * - Single-threaded event loop
 * - Minimal overhead
 * - Protocol-agnostic API
 * 
 * @author UVRPC Team
 * @date 2026
 * @version 1.0
 * 
 * @copyright Copyright (c) 2026
 * @license MIT License
 */

#ifndef UVBUS_H
#define UVBUS_H

#include <uv.h>
#include <stdint.h>
#include <stddef.h>

/* Debug logging macros - debug trace compiles out in release builds.
 *
 * NOTE: the macro name UVBUS_ERROR is intentionally NOT used because it
 * collides with the UVBUS_ERROR enum value below. Use UVBUS_LOG_ERROR for
 * always-on error/warning logging, UVBUS_LOG_DEBUG (or the legacy UVBUS_LOG
 * alias) for trace output that compiles out unless -DUVBUS_DEBUG is set. */
#ifdef UVBUS_DEBUG
#define UVBUS_LOG_DEBUG(fmt, ...) fprintf(stderr, "[UVBUS] " fmt "\n", ##__VA_ARGS__)
#else
#define UVBUS_LOG_DEBUG(fmt, ...) ((void)0)
#endif
#define UVBUS_LOG(fmt, ...) UVBUS_LOG_DEBUG(fmt, ##__VA_ARGS__)
#define UVBUS_LOG_ERROR(fmt, ...) fprintf(stderr, "[ERROR] " fmt "\n", ##__VA_ARGS__)

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief UVBus error codes
 * 
 * Error codes returned by UVBus API functions.
 */
typedef enum {
    UVBUS_OK = 0,                      /**< @brief Operation successful */
    UVBUS_ERROR = -1,                  /**< @brief General error */
    UVBUS_ERROR_INVALID_PARAM = -2,    /**< @brief Invalid parameter */
    UVBUS_ERROR_NO_MEMORY = -3,        /**< @brief Memory allocation failed */
    UVBUS_ERROR_NOT_CONNECTED = -4,    /**< @brief Not connected */
    UVBUS_ERROR_TIMEOUT = -5,          /**< @brief Operation timed out */
    UVBUS_ERROR_IO = -6,               /**< @brief I/O error */
    UVBUS_ERROR_ALREADY_EXISTS = -7,   /**< @brief Resource already exists */
    UVBUS_ERROR_NOT_FOUND = -8,        /**< @brief Resource not found */
    UVBUS_ERROR_NOT_IMPLEMENTED = -9,  /**< @brief Feature not implemented */
    UVBUS_ERROR_BUFFER_FULL = -10,     /**< @brief Send buffer full, try again later */
    UVBUS_ERROR_MAX_CLIENTS = -11,     /**< @brief Maximum clients reached (connection limit exceeded) */
    UVBUS_ERROR_MAX                    /**< @brief Maximum error code */
} uvbus_error_t;

/**
 * @brief UVBus transport types
 * 
 * Defines the available transport protocols.
 */
typedef enum {
    UVBUS_TRANSPORT_TCP = 0,         /**< @brief TCP transport */
    UVBUS_TRANSPORT_UDP = 1,         /**< @brief UDP transport */
    UVBUS_TRANSPORT_IPC = 2,         /**< @brief Unix domain socket (IPC) */
    UVBUS_TRANSPORT_INPROC = 3,      /**< @brief In-process transport (endpoints live in a caller-created registry passed via config; not thread-safe, not cross-loop) */
    UVBUS_TRANSPORT_SAMELOOP = 4   /**< @brief Same-loop transport (zero-lock, zero-copy, requires same uv_loop_t instance) */
} uvbus_transport_type_t;

/**
 * @brief Receive callback type
 * 
 * Called when data is received.
 * 
 * @param data Received data
 * @param size Data size
 * @param client_ctx Client context (for server)
 * @param server_ctx Server context
 */
typedef void (*uvbus_recv_callback_t)(const uint8_t* data, size_t size, void* client_ctx, void* server_ctx);

/**
 * @brief Connect callback type
 * 
 * Called when connection state changes.
 * 
 * @param status Connection status
 * @param ctx User context
 */
typedef void (*uvbus_connect_callback_t)(uvbus_error_t status, void* ctx);

/**
 * @brief Close callback type
 * 
 * Called when connection is closed.
 * 
 * @param ctx User context
 */
typedef void (*uvbus_close_callback_t)(void* ctx);

/**
 * @brief Error callback type
 * 
 * Called when an error occurs.
 * 
 * @param error_code Error code
 * @param error_msg Error message
 * @param ctx User context
 */
typedef void (*uvbus_error_callback_t)(uvbus_error_t error_code, const char* error_msg, void* ctx);

/* Forward declarations */
typedef struct uvbus uvbus_t;
typedef struct uvbus_config uvbus_config_t;
typedef struct uvbus_transport uvbus_transport_t;

/* Transport virtual function table */
typedef struct uvbus_transport_vtable {
    int (*listen)(void* impl, const char* address);
    int (*connect)(void* impl, const char* address);
    void (*disconnect)(void* impl);
    int (*send)(void* impl, const uint8_t* data, size_t size);
    int (*send_to)(void* impl, const uint8_t* data, size_t size, void* target);
    int (*broadcast)(void* impl, const uint8_t* data, size_t size);
    void (*free)(void* impl);
} uvbus_transport_vtable_t;

/* TLS settings for the TCP transport (only when built with UVRPC_ENABLE_TLS).
 *
 * Mutual TLS only: both peers present a certificate and both verify the other
 * against ca_pem. All three PEM fields are required; there is no one-way mode
 * and no "verify off" switch.
 *
 * Everything is PEM in memory -- the library never reads certificate files.
 * The strings are borrowed, not copied: they must stay valid until the bus is
 * freed, because the handshake happens later (listen/connect/accept), not at
 * creation time. */
typedef struct uvbus_tls_config {
    const char* ca_pem;        /**< Trust anchors used to verify the peer (required) */
    const char* cert_pem;      /**< Our certificate chain (required) */
    const char* key_pem;       /**< Our private key (required) */
    const char* server_name;   /**< Client: SNI + hostname check; NULL = address host */
} uvbus_tls_config_t;

/* Configuration */
struct uvbus_config {
    uv_loop_t* loop;
    uvbus_transport_type_t transport;
    const char* address;
    /* Registry the INPROC and SAMELOOP transports meet through. NULL for the
     * socket transports, which ignore it. See uvbus_config_set_loop_registry. */
    struct uvbus_loop_registry* registry;
    /* Callbacks */
    uvbus_recv_callback_t recv_cb;
    uvbus_connect_callback_t connect_cb;
    uvbus_close_callback_t close_cb;
    uvbus_error_callback_t error_cb;
    void* recv_ctx;       /**< Context for recv_cb */
    void* callback_ctx;   /**< Context for connect_cb, close_cb, error_cb */
    /* TLS for the TCP transport. Ignored when the build has no TLS support
     * or the transport is not TCP. */
    uvbus_tls_config_t tls;
    int tls_enabled;
};

/* Transport implementation base structure */
struct uvbus_transport {
    uvbus_transport_type_t type;
    uv_loop_t* loop;
    /* Registry retained by INPROC/SAMELOOP for as long as this transport
     * exists; released in the transport's free. */
    struct uvbus_loop_registry* registry;
    char* address;

    /* Parent bus reference */
    struct uvbus* parent_bus;

    /* Callbacks */
    uvbus_recv_callback_t recv_cb;
    uvbus_connect_callback_t connect_cb;
    uvbus_close_callback_t close_cb;
    uvbus_error_callback_t error_cb;
    void* recv_ctx;       /**< Context for recv_cb */
    void* callback_ctx;   /**< Context for connect_cb, close_cb, error_cb */

    /* One-shot connect callback installed by uvbus_connect_with_callback().
     * connect_cb points at a dispatcher while these are set; the dispatcher
     * puts the previous pair back before invoking the caller's callback, so a
     * later connect on this bus cannot report through a callback whose ctx
     * its owner was entitled to free when the first connect returned. */
    uvbus_connect_callback_t connect_once_cb;
    void* connect_once_ctx;
    uvbus_connect_callback_t connect_previous_cb;
    void* connect_previous_ctx;

    /* Notified when an accepted connection goes away, carrying the
     * connection's identity. Deliberately outside the public config:
     * uvbus_close_callback_t takes a single void*, which cannot say *which*
     * connection ended, and the layer above tracks clients by identity.
     * Set through uvbus_set_conn_close_handler() in src/uvbus_internal.h, and
     * fired before the connection's block is released. */
    void (*conn_close_cb)(void* client_ctx, void* server_ctx);
    void* conn_close_ctx;

    /* Flags */
    int is_server;
    int is_connected;

    /* Reference count, owned and manipulated by each transport.
     *
     * vtable->free() is a *release*, not a free: it drops this reference and
     * the transport is destroyed only when it reaches zero. A transport takes
     * an extra reference for every libuv callback that can still run against
     * it after release -- the connect callback on the socket transports, for
     * instance -- so releasing a transport whose connect is still in flight
     * defers the destruction instead of freeing memory the pending callback
     * would read. */
    int ref_count;

    /* Virtual function table */
    const uvbus_transport_vtable_t* vtable;

    /* Fast path function pointers (bypasses vtable for performance) */
    int (*fast_send)(void* impl, const uint8_t* data, size_t size);
    int (*fast_send_to)(void* impl, const uint8_t* data, size_t size, void* target);

    /* Transport-specific implementation */
    union {
        void* tcp_server;
        void* tcp_client;
        void* udp_server;
        void* udp_client;
        void* ipc_server;
        void* ipc_client;
        void* inproc_server;
        void* inproc_client;
        void* sameloop_server;
        void* sameloop_client;
    } impl;
};

/* UVBus main structure */
struct uvbus {
    uvbus_config_t config;
    uvbus_transport_t* transport;
    int is_active;
    
    /* Fast path function pointer for SAMELOOP transport (bypasses vtable) */
    int (*fast_send)(void* impl, const uint8_t* data, size_t size);
};

/* Core API */

/**
 * Create UVBus configuration
 */
uvbus_config_t* uvbus_config_new(void);

/**
 * Free UVBus configuration
 */
void uvbus_config_free(uvbus_config_t* config);

/**
 * Set event loop
 */
void uvbus_config_set_loop(uvbus_config_t* config, uv_loop_t* loop);

/* Registry for the INPROC and SAMELOOP transports.
 *
 * Those two transports meet through a registry rather than through the event
 * loop: a server and a client are built from independent configs, and the
 * registry is what lets them find each other. Create one, hand the same
 * pointer to every config that has to see the others, and free it once the
 * transports are done:
 *
 * @code
 * uvbus_loop_registry_t* reg = uvbus_loop_registry_new();
 * uvbus_config_set_loop_registry(scfg, reg);
 * uvbus_config_set_loop_registry(ccfg, reg);
 * ...
 * uvbus_free(server);
 * uvbus_free(client);
 * uvbus_loop_registry_free(reg);
 * @endcode
 *
 * TCP, UDP and IPC need none of this. Passing a registry to them is harmless
 * but ignored. Omitting it for INPROC or SAMELOOP is an error, reported when
 * the transport is created -- the framework does not fall back to any hidden
 * per-loop or process-wide state, so there is no way for two unrelated
 * endpoints to collide by accident. */
typedef struct uvbus_loop_registry uvbus_loop_registry_t;

/**
 * @brief Create a registry for the INPROC and SAMELOOP transports
 *
 * The registry carries no lock -- that is exactly what keeps the transports
 * lock-free. One registry may be shared by several loops that run on the SAME
 * thread (the intended use), but not by loops driven from different threads
 * concurrently: its refcount and endpoint lists would race. A program with one
 * loop per thread gives each thread its own registry.
 *
 * @return New registry, or NULL on allocation failure
 */
uvbus_loop_registry_t* uvbus_loop_registry_new(void);

/**
 * @brief Release a registry
 *
 * Transports hold their own references and keep the object alive, so this
 * only drops the caller's. Call it after the transports have been freed; the
 * bucket array goes with it, and a transport still holding a reference would
 * be reading freed memory.
 */
void uvbus_loop_registry_free(uvbus_loop_registry_t* registry);

/**
 * @brief Set the registry an INPROC or SAMELOOP transport belongs to
 *
 * @param config Configuration to update
 * @param registry Registry created with uvbus_loop_registry_new(), or NULL to
                 clear it
 */
void uvbus_config_set_loop_registry(uvbus_config_t* config, uvbus_loop_registry_t* registry);

/**
 * Set transport type
 */
void uvbus_config_set_transport(uvbus_config_t* config, uvbus_transport_type_t transport);

/**
 * Set address
 */
void uvbus_config_set_address(uvbus_config_t* config, const char* address);

/**
 * Enable TLS on the TCP transport for this configuration.
 *
 * @param config Configuration to update
 * @param tls TLS settings; PEM strings must outlive the bus. NULL disables TLS.
 * @return config on success, NULL when the build has no TLS support
 *         (UVRPC_ENABLE_TLS=OFF) or an argument is missing.
 */
uvbus_config_t* uvbus_config_set_tls(uvbus_config_t* config, const uvbus_tls_config_t* tls);

/**
 * Set receive callback
 */
void uvbus_config_set_recv_callback(uvbus_config_t* config, uvbus_recv_callback_t recv_cb, void* ctx);

/**
 * Set connect callback
 */
void uvbus_config_set_connect_callback(uvbus_config_t* config, uvbus_connect_callback_t connect_cb, void* ctx);

/**
 * Set close callback
 */
void uvbus_config_set_close_callback(uvbus_config_t* config, uvbus_close_callback_t close_cb, void* ctx);

/**
 * Set error callback
 */
void uvbus_config_set_error_callback(uvbus_config_t* config, uvbus_error_callback_t error_cb, void* ctx);

/* Server API */

/**
 * Create UVBus server
 */
uvbus_t* uvbus_server_new(uvbus_config_t* config);

/**
 * Start listening
 *
 * Binds the address on the first call. The listener stays bound across
 * uvbus_stop(), so a later call only resumes admission -- the same idempotent
 * rule uvbus_connect() follows for clients.
 */
uvbus_error_t uvbus_listen(uvbus_t* bus);

/**
 * Stop listening
 *
 * Marks the bus inactive: sends are refused until uvbus_listen() is called
 * again. The listener itself stays bound (the transports have no unbind that
 * keeps the bus), so uvbus_listen() resumes admission rather than rebinding
 * the address.
 */
void uvbus_stop(uvbus_t* bus);

/**
 * Send data on this bus's primary path.
 *
 * From a client, to its server. From a server, to all of its connected
 * clients -- the same operation as uvbus_broadcast(). Every transport
 * implements both directions; uvbus_client_send() is the client-only alias.
 */
uvbus_error_t uvbus_send(uvbus_t* bus, const uint8_t* data, size_t size);

/**
 * Send data to specific client (server only)
 */
uvbus_error_t uvbus_send_to(uvbus_t* bus, const uint8_t* data, size_t size, void* client);

/**
 * @brief Broadcast data to all connected clients (server only)
 *
 * Sends data to all connected clients. Unlike uvbus_send(), broadcast
 * uses the transport's optimized broadcast implementation when available,
 * which may use multicast or other efficient mechanisms.
 *
 * @param bus Pointer to uvbus server instance
 * @param data Data to broadcast
 * @param size Data size in bytes
 * @return UVBUS_OK on success, error code on failure
 */
uvbus_error_t uvbus_broadcast(uvbus_t* bus, const uint8_t* data, size_t size);

/* Client API */

/**
 * Create UVBus client
 */
uvbus_t* uvbus_client_new(uvbus_config_t* config);

/**
 * Connect to server
 */
uvbus_error_t uvbus_connect(uvbus_t* bus);

/**
 * Connect to server with callback
 *
 * The callback reports this attempt only. It runs once: the transport's
 * previous callback pair is restored before it is invoked, so a later
 * connect on the same bus does not report through it again. A callback armed
 * for an attempt that was refused synchronously is dropped before this
 * returns the error.
 */
uvbus_error_t uvbus_connect_with_callback(uvbus_t* bus, uvbus_connect_callback_t callback, void* ctx);

/**
 * Disconnect from server
 */
void uvbus_disconnect(uvbus_t* bus);

/**
 * Send data to server (client only)
 */
uvbus_error_t uvbus_client_send(uvbus_t* bus, const uint8_t* data, size_t size);

/* Common API */

/**
 * Get event loop
 */
uv_loop_t* uvbus_get_loop(uvbus_t* bus);

/**
 * Get transport type
 */
uvbus_transport_type_t uvbus_get_transport_type(uvbus_t* bus);

/**
 * Get address
 */
const char* uvbus_get_address(uvbus_t* bus);

/**
 * Check if connected
 */
int uvbus_is_connected(uvbus_t* bus);

/**
 * Check if server
 */
int uvbus_is_server(uvbus_t* bus);

/* Internal transport creation functions (not part of public API) */
uvbus_transport_t* create_tcp_transport(uvbus_transport_type_t type, uv_loop_t* loop);
uvbus_transport_t* create_udp_transport(uvbus_transport_type_t type, uv_loop_t* loop);
uvbus_transport_t* create_ipc_transport(uvbus_transport_type_t type, uv_loop_t* loop);
uvbus_transport_t* create_inproc_transport(uvbus_transport_type_t type, uv_loop_t* loop);

/**
 * Free UVBus
 */
void uvbus_free(uvbus_t* bus);


#ifdef __cplusplus
}
#endif

#endif /* UVBUS_H */