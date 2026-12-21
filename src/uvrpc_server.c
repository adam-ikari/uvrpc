/**
 * @file uvrpc_server.c
 * @brief UVRPC Async Server Implementation
 * 
 * Zero threads, Zero locks, Zero global variables
 * All I/O managed by libuv event loop
 * 
 * @author UVRPC Team
 * @date 2026
 * @version 1.0
 */

#include "../include/uvrpc.h"
#include "../include/uvrpc_allocator.h"
#include "uvbus_internal.h"
#include "uvrpc_flatbuffers.h"
#include "uvrpc_msgid.h"
#include "rpc_builder.h"
#include <uthash.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <time.h>

/* UVRPC_LOG_DEBUG / UVRPC_LOG_ERROR / UVRPC_LOG are provided by uvrpc.h */

/* Handler registry */
typedef struct handler_entry {
    char* name;
    uvrpc_handler_t handler;
    void* ctx;
    UT_hash_handle hh;  /* uthash handle */
} handler_entry_t;

/* Pending request - for ring buffer (used for stream connections) */
/* Server structure */
struct uvrpc_server {
    uv_loop_t* loop;
    char* address;
    uvbus_t* uvbus;
    handler_entry_t* handlers;
    int is_running;
    int current_clients;  /* Current connected clients */
    int max_clients;      /* Maximum clients; uvrpc_server_create clamps 0 to 1024 */
    
    /* Client tracking */
    void** client_ctxs;   /* Array of client contexts for tracking */
    int client_ctxs_capacity;  /* Capacity of client_ctxs array */
    
    /* User-defined context */
    uvrpc_context_t* ctx;
    
    /* Statistics */
    uint64_t total_requests;
    uint64_t total_responses;
    };
    
/*
 * One accepted connection went away. Take it out of the tracking table, so that
 * the count is a count and not a high-water mark.
 *
 * Compacting rather than leaving a hole: every loop over client_ctxs[] assumes
 * the first current_clients entries are live, and the scan below that decides
 * whether a request comes from a client already tracked is one of them -- a
 * hole would be read as an unknown pointer, and a client returning after a
 * reconnect would look new.
 *
 * The pointer is only ever compared, never dereferenced: it belongs to the
 * transport, which has already closed it or is about to free it.
 */
static void server_conn_closed(void* client_ctx, void* server_ctx) {
    uvrpc_server_t* server = (uvrpc_server_t*)server_ctx;

    if (!server || !client_ctx) {
        return;
    }

    for (int i = 0; i < server->current_clients; i++) {
        if (server->client_ctxs[i] != client_ctx) {
            continue;
        }

        memmove(&server->client_ctxs[i],
                &server->client_ctxs[i + 1],
                (size_t)(server->current_clients - i - 1) * sizeof(void*));
        server->current_clients--;
        UVRPC_LOG("Client disconnected, total clients: %d", server->current_clients);
        return;
    }
}

/* Answer one request with an error frame, addressed to the transport's client
 * identity. Used when a request cannot be admitted or tracked: the caller is
 * connected and waiting, so silence costs it the whole deadline. The msgid is
 * extracted only from a frame flatcc has verified -- the old direct
 * RpcFrame_as_root() read a peer-chosen uoffset without a size check. */
static void refuse_request(uvrpc_server_t* server, void* client_ctx,
                           const uint8_t* data, size_t size,
                           int32_t error_code, const char* error_msg) {
    uint32_t msgid = 0;
    uvrpc_frame_msgid_or_zero(data, size, &msgid);

    uint8_t* resp_buf = NULL;
    size_t resp_size = 0;
    if (uvrpc_encode_error(msgid, error_code, error_msg,
                           &resp_buf, &resp_size) == UVRPC_OK) {
        uvbus_send_to(server->uvbus, resp_buf, resp_size, client_ctx);
        uvrpc_free_encoded(resp_buf);
    }
}

/* Server receive callback */
static void server_recv_callback(const uint8_t* data, size_t size, void* client_ctx, void* server_ctx) {
    uvrpc_server_t* server = (uvrpc_server_t*)server_ctx;

    UVRPC_LOG("Received %zu bytes, server=%p", size, (void*)server);

    if (!server) {
        return;
    }

    /* A transport can fail to identify the peer: the UDP table is fixed at
     * 1024 slots and passes NULL when it is full (uvbus_transport_udp.c). NULL
     * is not an identity -- it cannot be compared, stored, or ever removed,
     * because server_conn_closed() has no peer to report it -- and the ledger
     * below is scanned by pointer, so storing it would permanently consume a
     * max_clients slot. Drop the datagram instead: there is no one to reply
     * to, and running a request whose answer cannot be delivered invites
     * duplicate side effects when the caller retries. */
    if (!client_ctx) {
        UVRPC_LOG("Dropping a request from a peer with no transport slot");
        return;
    }

    /* Check if this is a new client */
    int is_new_client = 1;
    for (int i = 0; i < server->current_clients; i++) {
        if (server->client_ctxs[i] == client_ctx) {
            is_new_client = 0;
            break;
        }
    }
    
    /* A stopped server takes on no new clients. That and a full server are
     * the same refusal, so they share this branch and differ only in the code
     * and the words that go back. The clients already in the table are
     * untouched either way -- is_new_client is false for them -- which is the
     * other half of what uvrpc_server_stop() promises. */
    int not_accepting = !server->is_running;
    int at_capacity = server->max_clients > 0 &&
                      server->current_clients >= server->max_clients;

    if (is_new_client && (not_accepting || at_capacity)) {
        UVRPC_LOG("Rejecting new client: %s, current_clients=%d, client_ctx=%p",
                  not_accepting ? "server not accepting" : "max clients reached",
                  server->current_clients, client_ctx);
        
        /* Extract msgid only from a frame flatcc has verified. The old direct
         * RpcFrame_as_root() read a peer-chosen uoffset without a size check. */
        uint32_t msgid = 0;
        uvrpc_frame_msgid_or_zero(data, size, &msgid);
        
        UVRPC_LOG("Sending error response: msgid=%u", msgid);
        
        /* Sent as an error frame, not a response frame. A response would put
         * the code and message in the bytes the caller expects to be its
         * result, and the client would hand that over as a successful answer
         * -- which is what this branch did: a refused client saw UVRPC_OK and
         * a result that was the raw [code, length, message] the refusal had
         * built. uvrpc_encode_error() is the same encoder
         * uvrpc_request_send_response() uses for its own failures. */
        char error_msg[64];
        if (not_accepting) {
            snprintf(error_msg, sizeof(error_msg),
                     "Server is not accepting new connections");
        } else {
            snprintf(error_msg, sizeof(error_msg),
                     "Maximum clients reached (%d)", server->max_clients);
        }

        int32_t error_code = not_accepting ? UVRPC_ERROR_INVALID_STATE
                                           : UVRPC_ERROR_MAX_CLIENTS;
        refuse_request(server, client_ctx, data, size, error_code, error_msg);
        return;
    }
    
    /* Add new client to tracking array */
    if (is_new_client) {
        /* Expand array if needed */
        if (server->current_clients >= server->client_ctxs_capacity) {
            int new_capacity = server->client_ctxs_capacity * 2;
            void** new_array = (void**)uvrpc_realloc(server->client_ctxs, sizeof(void*) * new_capacity);
            if (!new_array) {
                UVRPC_LOG_ERROR("Failed to expand client tracking array");
                /* The transport knows who sent this and the request is
                 * addressed; only the tracking table is out of room. Answer
                 * instead of dropping it -- a silent drop leaves the caller
                 * waiting for its deadline with no way to learn why. */
                refuse_request(server, client_ctx, data, size,
                               UVRPC_ERROR_NO_MEMORY,
                               "Out of memory tracking the client");
                return;
            }
            server->client_ctxs = new_array;
            server->client_ctxs_capacity = new_capacity;
        }
        server->client_ctxs[server->current_clients++] = client_ctx;
        UVRPC_LOG("New client connected, total clients: %d", server->current_clients);
    }

    /* Decode request */
    uint32_t msgid = 0;
    char* method = NULL;
    const uint8_t* params = NULL;
    size_t params_size = 0;

    UVRPC_LOG("Decoding request...");
    
    int decode_status = uvrpc_decode_request(data, size, &msgid, &method,
                                             &params, &params_size);
    if (decode_status != UVRPC_OK) {
        UVRPC_LOG("Failed to decode request (size=%zu)", size);
        UVRPC_LOG_ERROR("Failed to decode request (size=%zu)", size);
        /* A frame that was structurally valid enough to yield a msgid but
         * whose request could not be materialized (allocation failure) gets an
         * answer: the caller would otherwise wait for its deadline with no
         * way to learn why. A malformed frame never reaches a msgid and is
         * still dropped -- there is nobody to address an answer to. */
        if (decode_status == UVRPC_ERROR_NO_MEMORY && msgid != 0) {
            uint8_t* resp_data = NULL;
            size_t resp_size = 0;
            if (uvrpc_encode_error(msgid, UVRPC_ERROR_NO_MEMORY,
                                   "Out of memory decoding the request",
                                   &resp_data, &resp_size) == UVRPC_OK) {
                uvbus_send_to(server->uvbus, resp_data, resp_size, client_ctx);
                uvrpc_free_encoded(resp_data);
            }
        }
        /* Note: client_ctx is managed by the transport layer, not freed here */
        return;
    }

    UVRPC_LOG("Decoded: msgid=%u, method=%s, params_size=%zu", msgid, method ? method : "(null)", params_size);

    /* Create lowercase copy for case-insensitive matching */
    char* method_lower = NULL;
    if (method) {
        method_lower = uvrpc_strdup(method);
        if (method_lower) {
            for (char* p = method_lower; *p; p++) {
                *p = tolower((unsigned char)*p);
            }
        }
    }
    
    /* Find handler using lowercase method name.
     * A frame that decodes without a method name cannot be dispatched, and
     * HASH_FIND_STR would run strcmp() on the NULL key -- so leave entry NULL
     * and let the "not found" path below answer it. A method that WAS there
     * but whose lowercase copy could not be allocated is a different answer:
     * an allocation failure, not an unknown method. */
    handler_entry_t* entry = NULL;
    int method_copy_failed = (method != NULL && method_lower == NULL);
    if (method_lower) {
        HASH_FIND_STR(server->handlers, method_lower, entry);
    } else if (method_copy_failed) {
        UVRPC_LOG_ERROR("Could not copy the method name");
    } else {
        UVRPC_LOG_ERROR("Request carries no method name");
    }
    
    /* Free the lowercase copy */
    if (method_lower) {
        uvrpc_free(method_lower);
    }
    
    if (entry && entry->handler) {
        /* Increment request counter */
        server->total_requests++;

        /* Create request structure */
        uvrpc_request_t req;
        req.server = server;
        req.msgid = msgid;
        req.method = method;
        req.params = (uint8_t*)params;
        req.params_size = params_size;
        req.client_ctx = client_ctx;
        req.user_data = NULL;

        /* Call handler - handler is responsible for sending response */
        entry->handler(&req, entry->ctx);

        /* Note: client_ctx is managed by the transport layer, not freed here */

        /* Free decoded method */
        uvrpc_free_decoded(method);
    } else {
        /* Handler not found, send error response */
        UVRPC_LOG_ERROR("Handler not found: '%s'", method ? method : "(no method name)");
        uint8_t* resp_data = NULL;
        size_t resp_size = 0;

        /* Encoded as an error frame, not a response frame. A response would be
         * indistinguishable from a handler that legitimately returned a small
         * integer followed by text, and the client would hand that to the caller
         * as a successful result. */
        int32_t lookup_code = method_copy_failed ? UVRPC_ERROR_NO_MEMORY
                                                 : UVRPC_ERROR_NOT_FOUND;
        uvrpc_encode_error(msgid, lookup_code,
                           method_copy_failed ? "Out of memory"
                                              : "Method not found",
                           &resp_data, &resp_size);

        if (resp_data) {
            /* Send error response via UVBus */
            uvbus_t* uvbus = server->uvbus;
            if (uvbus) {
                uvbus_send_to(uvbus, resp_data, resp_size, client_ctx);
            }
            uvrpc_free_encoded(resp_data);
        }

        /* Note: client_ctx is managed by the transport layer, not freed here */

        uvrpc_free_decoded(method);
    }
}

/* Server statistics */
uint64_t uvrpc_server_get_total_requests(uvrpc_server_t* server) {
    if (!server) return 0;
    return server->total_requests;
}

uint64_t uvrpc_server_get_total_responses(uvrpc_server_t* server) {
    if (!server) return 0;
    return server->total_responses;
}

/* Create server */
uvrpc_server_t* uvrpc_server_create(uvrpc_config_t* config) {
    if (!config || !config->loop || !config->address) return NULL;
    
    uvrpc_server_t* server = uvrpc_calloc(1, sizeof(uvrpc_server_t));
    if (!server) return NULL;

    server->loop = config->loop;
    server->address = uvrpc_strdup(config->address);
    if (!server->address) {
        uvrpc_free(server);
        return NULL;
    }
    server->handlers = NULL;
    server->is_running = 0;
    server->current_clients = 0;
    server->max_clients = (config->max_clients > 0) ? config->max_clients : 1024;
    server->client_ctxs = NULL;
    server->client_ctxs_capacity = 0;
    
    /* Allocate client tracking array */
    server->client_ctxs_capacity = 128;  /* Initial capacity */
    server->client_ctxs = (void**)uvrpc_calloc(server->client_ctxs_capacity, sizeof(void*));
    if (!server->client_ctxs) {
        uvrpc_free(server->address);
        uvrpc_free(server);
        return NULL;
    }

    /* Create UVBus configuration */
    uvbus_config_t* bus_config = uvbus_config_new();
    if (!bus_config) {
        uvrpc_free(server->client_ctxs);
        uvrpc_free(server->address);
        uvrpc_free(server);
        return NULL;
    }
    
    uvbus_config_set_loop(bus_config, config->loop);
    uvbus_config_set_loop_registry(bus_config, config->registry);
    
    /* Transport type is now uvbus_transport_type_t, no mapping needed */
    uvbus_config_set_transport(bus_config, config->transport);
    uvbus_config_set_address(bus_config, server->address);
    if (config->tls_enabled) {
        uvbus_config_set_tls(bus_config, &config->tls);
    }
    
    /* Set up receive callback */
    uvbus_config_set_recv_callback(bus_config, server_recv_callback, server);
    
    /* Create UVBus server */
    server->uvbus = uvbus_server_new(bus_config);
    if (!server->uvbus) {
        uvbus_config_free(bus_config);
        uvrpc_free(server->client_ctxs);
        uvrpc_free(server->address);
        uvrpc_free(server);
        return NULL;
    }
    
    /* Tell the transport to report the connections it loses. Without this the
     * tracking table above only ever grows, and max_clients -- enforced against
     * that same number -- ends up rejecting every client after the first one
     * that has come and gone. */
    uvbus_set_conn_close_handler(server->uvbus, server_conn_closed, server);

    uvbus_config_free(bus_config);
    
    return server;
}

/* Start server */
int uvrpc_server_start(uvrpc_server_t* server) {
    if (!server || !server->uvbus) return UVRPC_ERROR_INVALID_PARAM;

    if (server->is_running) return UVRPC_OK;

    /* stop() only closes admission, so the listener from the first start is
     * still bound. uvbus_listen() is idempotent for that case (it resumes
     * admission instead of binding again), so this call is the same on the
     * first and every later start. */
    uvbus_error_t err = uvbus_listen(server->uvbus);
    if (err != UVBUS_OK) {
        /* Map UVBus errors to UVRPC errors */
        switch (err) {
            case UVBUS_ERROR_ALREADY_EXISTS:
                return UVRPC_ERROR_ALREADY_EXISTS;
            case UVBUS_ERROR_NO_MEMORY:
                return UVRPC_ERROR_NO_MEMORY;
            case UVBUS_ERROR_INVALID_PARAM:
                return UVRPC_ERROR_INVALID_PARAM;
            default:
                return UVRPC_ERROR_TRANSPORT;
        }
    }
    
    server->is_running = 1;
    
    UVRPC_LOG("Server started on %s", server->address);
    
    return UVRPC_OK;
}

/* Stop server */
void uvrpc_server_stop(uvrpc_server_t* server) {
    if (!server) return;
    
    server->is_running = 0;
}

/* Free server */
void uvrpc_server_free(uvrpc_server_t* server) {
    if (!server) return;
    
    uvrpc_server_stop(server);
    
    /* Free UVBus */
    if (server->uvbus) {
        uvbus_free(server->uvbus);
    }
    
    /* Free handlers. Plain removal of the head instead of HASH_ITER: cppcheck
     * cannot parse uthash's iterator macro and reports its temporaries as
     * uninitialized (the CI static-analysis job runs with --error-exitcode). */
    while (server->handlers) {
        handler_entry_t* entry = server->handlers;
        /* cppcheck-suppress internalAstError */
        HASH_DEL(server->handlers, entry);
        uvrpc_free(entry->name);
        uvrpc_free(entry);
    }
    
    /* Free client tracking array */
    if (server->client_ctxs) {
        uvrpc_free(server->client_ctxs);
    }

    uvrpc_free(server->address);
    uvrpc_free(server);
}

/* Register handler */
int uvrpc_server_register(uvrpc_server_t* server, const char* method,
                          uvrpc_handler_t handler, void* ctx) {
    if (!server || !method || !handler) return UVRPC_ERROR_INVALID_PARAM;
    
    
    /* Method names are case-insensitive: server_recv_callback lowercases the
     * incoming name before HASH_FIND_STR. The duplicate check must use the same
     * key, otherwise registering "echo" and then "Echo" both succeed and the
     * second entry silently takes over the route (HASH_FIND returns the first
     * match, but HASH_ADD appends a second key that compares equal). */
    char* method_lower = uvrpc_strdup(method);
    if (!method_lower) return UVRPC_ERROR_NO_MEMORY;
    for (char* p = method_lower; *p; p++) {
        *p = tolower((unsigned char)*p);
    }

    handler_entry_t* entry = NULL;
    HASH_FIND_STR(server->handlers, method_lower, entry);
    if (entry) {
        uvrpc_free(method_lower);
        return UVRPC_ERROR_ALREADY_EXISTS;
    }

    entry = uvrpc_calloc(1, sizeof(handler_entry_t));
    if (!entry) {
        uvrpc_free(method_lower);
        return UVRPC_ERROR_NO_MEMORY;
    }

    entry->name = method_lower;  /* Lowercase in the hash table, as before */
    entry->handler = handler;
    entry->ctx = ctx;

    HASH_ADD_STR(server->handlers, name, entry);

    return UVRPC_OK;
}

/* Set context */
void uvrpc_server_set_context(uvrpc_server_t* server, uvrpc_context_t* ctx) {
    if (server) {
        server->ctx = ctx;
    }
}

/* Get context */
uvrpc_context_t* uvrpc_server_get_context(uvrpc_server_t* server) {
    return server ? server->ctx : NULL;
}

/* Get client count */
int uvrpc_server_get_client_count(uvrpc_server_t* server) {
    return server ? server->current_clients : 0;
}

/* What a response send should report about its target: OK when the client
 * that sent the request is still in the server's table, NOT_CONNECTED when it
 * is gone, INVALID_PARAM when the request itself is unusable.
 *
 * A handler may run the event loop (a blocking await), and a disconnect
 * processed inside it removes the client from the table before the transport
 * can free its block (server_conn_closed() runs first on every transport).
 * The table is therefore the authority on "is this target still alive", and
 * the pointer is only compared, never dereferenced, so looking up a stale one
 * is safe. */
static int request_target_error(uvrpc_request_t* req) {
    if (!req || !req->server || !req->client_ctx) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    uvrpc_server_t* server = req->server;
    int found = 0;
    for (int i = 0; i < server->current_clients; i++) {
        if (server->client_ctxs[i] == req->client_ctx) {
            found = 1;
            break;
        }
    }
    return found ? UVRPC_OK : UVRPC_ERROR_NOT_CONNECTED;
}

/* Send response */
void uvrpc_request_send_response(uvrpc_request_t* req, int status,
                                  const uint8_t* result, size_t result_size) {
    if (status != UVRPC_OK) {
        /* The status is the callers only way to say "this failed": encoding it
         * as a plain result frame handed the caller UVRPC_OK and the error
         * payload as its answer. Answering with the error frame keeps the two
         * apart, and uvrpc_response_send_error already owns that path (it also
         * reports a failed send). */
        (void)uvrpc_response_send_error(req, status, NULL);
        return;
    }

    int target_error = request_target_error(req);
    if (target_error != UVRPC_OK) {
        UVRPC_LOG_ERROR("send_response: no live client (req=%p, error=%d)", (void*)req, target_error);
        return;
    }

    uvrpc_server_t* server = req->server;

    /* Encode response (type=1, last) */
    uint8_t* resp_data = NULL;
    size_t resp_size = 0;

    if (uvrpc_encode_response(req->msgid, result, result_size,
                              &resp_data, &resp_size) == UVRPC_OK) {
        /* Send response via UVBus */
        uvbus_t* uvbus = server->uvbus;
        uvbus_error_t err = uvbus_send_to(uvbus, resp_data, resp_size, req->client_ctx);
        if (err == UVBUS_OK) {
            server->total_responses++;
        } else {
            UVRPC_LOG_ERROR("Failed to send response: %d (client_ctx=%p)", err, req->client_ctx);
        }
        uvrpc_free_encoded(resp_data);
    }
    
    /* Note: client_ctx is managed by the transport layer, not freed here
     * TCP: client_ctx is a long-lived client structure
     * UDP: client_ctx is a pointer to the address in the receive buffer
     * IPC: client_ctx is a long-lived client structure
     * INPROC: client_ctx is a long-lived endpoint structure
     */
}
/* Send response (type=2, more to come) */
void uvrpc_request_send_response_more(uvrpc_request_t* req, const uint8_t* result, size_t result_size) {
    if (!req || !req->server || !req->client_ctx) {
        UVRPC_LOG_ERROR("send_response_more: invalid request or client_ctx is NULL (req=%p, server=%p, client_ctx=%p)",
                (void*)req, req ? (void*)req->server : NULL, req ? (void*)req->client_ctx : NULL);
        return;
    }
    int target_error = request_target_error(req);
    if (target_error != UVRPC_OK) {
        UVRPC_LOG_ERROR("send_response_more: no live client (req=%p, error=%d)", (void*)req, target_error);
        return;
    }

    uvrpc_server_t* server = req->server;

    /* Encode response (type=2, more to come) */
    uint8_t* resp_data = NULL;
    size_t resp_size = 0;

    if (uvrpc_encode_response_more(req->msgid, result, result_size,
                                    &resp_data, &resp_size) == UVRPC_OK) {
        /* Send response via UVBus */
        uvbus_t* uvbus = server->uvbus;
        uvbus_error_t err = uvbus_send_to(uvbus, resp_data, resp_size, req->client_ctx);
        if (err == UVBUS_OK) {
            server->total_responses++;
        } else {
            UVRPC_LOG_ERROR("Failed to send response_more: %d (client_ctx=%p)", err, req->client_ctx);
        }
        uvrpc_free_encoded(resp_data);
    }
}

/* Free request */
void uvrpc_request_free(uvrpc_request_t* req) {
    if (!req) return;
    /* Note: method and params point to frame data, don't free them here */
}

/* Send response */
int uvrpc_response_send(uvrpc_request_t* req, const uint8_t* result, size_t result_size) {
    if (!req || !req->server || !req->client_ctx) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    int target_error = request_target_error(req);
    if (target_error != UVRPC_OK) {
        return target_error;
    }

    /* Encode response */
    uint8_t* response_data;
    size_t response_size;

    if (uvrpc_encode_response(req->msgid, result, result_size,
                              &response_data, &response_size) != UVRPC_OK) {
        return UVRPC_ERROR_TRANSPORT;
    }

    /* Send response via UVBus */
    uvbus_t* uvbus = req->server->uvbus;
    uvbus_error_t err = uvbus_send_to(uvbus, response_data,
                                       response_size, req->client_ctx);

    uvrpc_free_encoded(response_data);

    if (err != UVBUS_OK) {
        return UVRPC_ERROR_TRANSPORT;
    }

    req->server->total_responses++;
    
    /* Note: client_ctx is managed by the transport layer, not freed here */

    return UVRPC_OK;
}

/* Send error response */
int uvrpc_response_send_error(uvrpc_request_t* req, int32_t error_code, const char* error_message) {
    if (!req || !req->server || !req->client_ctx) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    int target_error = request_target_error(req);
    if (target_error != UVRPC_OK) {
        return target_error;
    }

    /* Encode error in response data payload: code + message */
    /* As an error frame, not a response frame. A response would put the code
     * and message in the bytes the caller expects to be its result, and the
     * client would hand that over as a successful answer. */
    uint8_t* response_data;
    size_t response_size;

    int ret = uvrpc_encode_error(req->msgid, error_code, error_message,
                                 &response_data, &response_size);

    if (ret != UVRPC_OK) {
        return UVRPC_ERROR_TRANSPORT;
    }

    /* Send response via UVBus */
    uvbus_t* uvbus = req->server->uvbus;
    uvbus_error_t err = uvbus_send_to(uvbus, response_data,
                                       response_size, req->client_ctx);

    uvrpc_free_encoded(response_data);

    if (err != UVBUS_OK) {
        return UVRPC_ERROR_TRANSPORT;
    }

    req->server->total_responses++;
    
    /* Note: client_ctx is managed by the transport layer, not freed here */

    return UVRPC_OK;
}

/* Send streaming chunk - now implemented as multiple Response frames */
int uvrpc_response_send_stream(uvrpc_request_t* req, const uint8_t* chunk,
                                size_t chunk_size, int is_last) {

    if (!req || !req->server || !req->client_ctx) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    int target_error = request_target_error(req);
    if (target_error != UVRPC_OK) {
        return target_error;
    }

    /* A non-final chunk is a ResponseMore (type=2) so the client keeps its
     * callback slot; only the final chunk is a Response (type=1). Encoding
     * every chunk as type=1 released the slot after the first chunk and made
     * the client drop all the others. */
    uint8_t* resp_data = NULL;
    size_t resp_size = 0;
    int ret = is_last
                  ? uvrpc_encode_response(req->msgid, chunk, chunk_size,
                                          &resp_data, &resp_size)
                  : uvrpc_encode_response_more(req->msgid, chunk, chunk_size,
                                               &resp_data, &resp_size);
    if (ret != UVRPC_OK) {
        return ret;
    }

    uvbus_error_t err = uvbus_send_to(req->server->uvbus, resp_data, resp_size,
                                      req->client_ctx);
    uvrpc_free_encoded(resp_data);
    if (err != UVBUS_OK) {
        return UVRPC_ERROR_TRANSPORT;
    }

    req->server->total_responses++;
    return UVRPC_OK;
}
