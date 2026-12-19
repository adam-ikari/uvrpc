/**
 * @file uvrpc_client.c
 * @brief UVRPC Async Client Implementation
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
#include "uvrpc_client_internal.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* UVRPC_LOG_DEBUG / UVRPC_LOG_ERROR / UVRPC_LOG are provided by uvrpc.h */

/* Forward declarations */
static int uvrpc_client_call_no_retry_internal(uvrpc_client_t* client, const char* method,
                                                const uint8_t* params, size_t params_size,
                                                uvrpc_callback_t callback, void* ctx,
                                                void (*release)(void* ctx));

/* Pending callback - one slot per request awaiting its final response */
typedef struct pending_callback {
    uint32_t msgid;          /* Message ID for validation */
    uvrpc_callback_t callback;
    void* ctx;
    void (*release)(void* ctx);  /* owns resources attached to ctx; called once */
    uint64_t deadline_ms;    /* Monotonic ms after which this slot is reclaimed
                              * and the callback is invoked with
                              * UVRPC_ERROR_TIMEOUT; 0 = no deadline */
} pending_callback_t;

/* Client structure */
struct uvrpc_client {
    uv_loop_t* loop;
    char* address;
    uvbus_t* uvbus;
    int is_connected;
    /* A connect attempt is in flight. One at a time: a second uvbus_connect()
     * would overwrite the transport's connection block, leaking the first and
     * delivering every message twice. Cleared by the callback that ends the
     * attempt, or by the refusal path. */
    int is_connecting;
    uvrpc_msgid_ctx_t* msgid_ctx;  /* Message ID generator */

    /* User-defined context */
    uvrpc_context_t* ctx;

    /* User connect callback */
    uvrpc_connect_callback_t user_connect_callback;
    void* user_connect_ctx;

    /* Pending callbacks ring buffer (dynamically allocated based on config) */
    pending_callback_t** pending_callbacks;
    int max_pending_callbacks;  /* Size of ring buffer (must be power of 2) */

    /* Concurrency control. current_concurrent counts registered pending
     * callbacks - requests awaiting their final response. Oneway sends are not
     * counted because they never take a slot. */
    int max_concurrent;         /* Max concurrent requests */
    int current_concurrent;     /* Current pending request count */
    int timeout_ms;             /* Request deadline in ms; 0 = disabled */

    /* Deadline sweep index. The ring defaults to 1024 slots, and scanning all
     * of them on every call is far more expensive than the RPC itself. Keep the
     * number of live deadlines and the earliest one, so a sweep is a constant
     * time check unless a deadline has actually passed. UINT64_MAX means no
     * live deadline; 0 means "unknown, run a validating scan". */
    int sweep_active_deadlines;
    uint64_t sweep_min_deadline_ms;
    /* Release count, not a free count. A connect attempt is asynchronous and
     * its callback carries this pointer, so the struct has to outlive a
     * uvrpc_client_free() issued while the attempt is still in flight -- which
     * is what "connect, give up, free the client" does. */
    int ref_count;

    /* Retry configuration */
    int max_retries;            /* Maximum retry attempts (default: 0 = no retry) */
};

/* Cleanup pending callback */
static void cleanup_pending_callback(pending_callback_t* pending) {
    if (!pending) return;
    if (pending->release) {
        pending->release(pending->ctx);
    }
    uvrpc_free(pending);
}

/* Slot bookkeeping for the deadline sweep index. Every path that takes or
 * releases a pending slot goes through one of these, so the index cannot drift
 * from the ring. A release of the earliest deadline leaves the minimum stale;
 * 0 marks it unknown and the next sweep recomputes it. */
static void pending_slot_take(uvrpc_client_t* client, uint32_t idx,
                              pending_callback_t* pending) {
    client->pending_callbacks[idx] = pending;
    client->current_concurrent++;
    if (pending->deadline_ms != 0) {
        client->sweep_active_deadlines++;
        if (pending->deadline_ms < client->sweep_min_deadline_ms) {
            client->sweep_min_deadline_ms = pending->deadline_ms;
        }
    }
}

static void pending_slot_release(uvrpc_client_t* client, uint32_t idx,
                                 pending_callback_t* pending) {
    client->pending_callbacks[idx] = NULL;
    if (client->current_concurrent > 0) client->current_concurrent--;
    if (pending->deadline_ms != 0) {
        if (client->sweep_active_deadlines > 0) client->sweep_active_deadlines--;
        if (client->sweep_active_deadlines == 0) {
            client->sweep_min_deadline_ms = UINT64_MAX;
        } else if (pending->deadline_ms == client->sweep_min_deadline_ms) {
            client->sweep_min_deadline_ms = 0;
        }
    }
    cleanup_pending_callback(pending);
}

/* Undo the slots a refused batch registered. The caller is told the batch
 * failed, so none of it may stay registered: a slot left behind is held until a
 * response -- or forever, on a transport that loses one. Keyed by msgid, so a
 * slot a response already completed (and a later call reused) is left alone. */
static int call_batch_refuse(uvrpc_client_t* client, uint32_t* sent,
                             uint32_t* stack_sent, int registered, int error) {
    for (int i = registered - 1; i >= 0; i--) {
        uint32_t idx = sent[i] & (client->max_pending_callbacks - 1);
        pending_callback_t* pending = client->pending_callbacks[idx];
        if (pending && pending->msgid == sent[i]) {
            pending_slot_release(client, idx, pending);
        }
    }
    if (sent != stack_sent) {
        uvrpc_free(sent);
    }
    return error;
}

/* Monotonic milliseconds, same clock the async layer and uvasync use. Only
 * ever compared against a stored deadline, so it does not have to be the
 * libuv clock. */
static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

/* How many expired callbacks one sweep pass reclaims and reports. A pass
 * collects this many, hands them all over, and starts again, so the working
 * set stays on the stack no matter how large the ring is. */
#define UVRPC_SWEEP_BATCH 32

typedef struct expired_slot {
    uvrpc_callback_t callback;
    void* ctx;
    uint32_t msgid;
} expired_slot_t;

/* Reclaim pending callbacks whose deadline has passed.
 *
 * A slot is otherwise only released when a response for its msgid arrives, so
 * on a transport that can drop a datagram a lost response consumes it until the
 * client is disconnected -- and the only symptom is UVRPC_ERROR_RATE_LIMITED
 * much later, once the ring is exhausted.
 *
 * Unlink-then-invoke, in that order, on purpose: every expired slot is removed
 * from the table and freed before any callback runs, so a callback that issues
 * another request and re-enters this function cannot find -- let alone free --
 * a slot that is about to be reported.
 */
static void sweep_expired_pending(uvrpc_client_t* client) {
    if (client->timeout_ms <= 0) return;
    if (client->sweep_active_deadlines == 0) return;

    /* The ring is 1024 slots by default (it was 65536 before 2026-11-24);
     * scanning it without an expired deadline is the common case and was
     * costing more than the RPC. The index is a lower bound: a stale entry
     * can only cause an extra scan, never a missed timeout. */
    uint64_t first_now = monotonic_ms();
    if (client->sweep_min_deadline_ms != 0 &&
        client->sweep_min_deadline_ms > first_now) {
        return;
    }

    expired_slot_t batch[UVRPC_SWEEP_BATCH];

    for (;;) {
        uint64_t now = monotonic_ms();
        int found = 0;
        uint64_t next_min = UINT64_MAX;
        int scan_complete = 1;

        for (int i = 0; i < client->max_pending_callbacks; i++) {
            pending_callback_t* pending = client->pending_callbacks[i];
            if (!pending) continue;
            if (pending->deadline_ms == 0) continue;
            if (pending->deadline_ms > now) {
                if (pending->deadline_ms < next_min) {
                    next_min = pending->deadline_ms;
                }
                continue;
            }

            batch[found].callback = pending->callback;
            batch[found].ctx = pending->ctx;
            batch[found].msgid = pending->msgid;
            found++;
            pending_slot_release(client, (uint32_t)i, pending);

            if (found == UVRPC_SWEEP_BATCH) {
                scan_complete = 0; /* rest of the ring was not examined */
                break;
            }
        }

        /* An incomplete scan cannot claim a minimum; 0 forces a validating
         * scan next time, which is still far cheaper than sweeping per call. */
        client->sweep_min_deadline_ms = scan_complete ? next_min : 0;

        if (found == 0) return;

        /* The table is consistent again; now tell the application. */
        for (int i = 0; i < found; i++) {
            uvrpc_response_t resp;
            memset(&resp, 0, sizeof(resp));
            resp.status = UVRPC_ERROR_TIMEOUT;
            resp.msgid = batch[i].msgid;
            resp.error_code = UVRPC_ERROR_TIMEOUT;
            resp.error_message = "request timed out: no response received";
            if (batch[i].callback) {
                batch[i].callback(&resp, batch[i].ctx);
            }
        }
    }
}

/* Transport connect callback */
static void client_destroy(uvrpc_client_t* client);

/*
 * Drop the reference uvrpc_client_connect() took before it called
 * uvbus_connect(). Exactly one of two things happens to that hold: the
 * attempt reaches a callback, which drops it here, or the transport refuses
 * on the spot and no callback ever runs, in which case the refusal path has
 * to drop it instead. Which one runs is decided by uvbus_connect()'s return
 * value, so the two can never both fire -- but if neither does the client is
 * never destroyed, because uvrpc_client_free()'s own drop accounts only for
 * the reference uvrpc_client_create() took.
 */
static void client_drop_connect_hold(uvrpc_client_t* client) {
    if (--client->ref_count == 0) {
        client_destroy(client);
    }
}

static void client_connect_callback(int status, void* ctx) {
    uvrpc_client_t* client = (uvrpc_client_t*)ctx;

    UVRPC_LOG_DEBUG("client_connect_callback: status=%d, client=%p, user_ctx=%p",
              status, (void*)client, (void*)(client ? client->user_connect_ctx : NULL));

    if (client) {
        client->is_connecting = 0;
        client->is_connected = (status == 0);

        /* Set bus->is_active for synchronous transports (INPROC, SAMELOOP) */
        if (client->uvbus && status == 0) {
            client->uvbus->is_active = 1;
        }

        /* Call user's connect callback if provided */
        if (client->user_connect_callback) {
            uvrpc_connect_callback_t cb = client->user_connect_callback;
            client->user_connect_callback = NULL;
            UVRPC_LOG_DEBUG("Calling user connect callback");
            cb(status, client->user_connect_ctx);
        } else {
            /* Normal path: uvrpc_client_connect() (no callback) was used */
            UVRPC_LOG_DEBUG("No user connect callback registered (connection status=%d)", status);
        }
    } else {
        UVRPC_LOG_ERROR("client_connect_callback: client is NULL");
    }

    if (status != 0) {
        UVRPC_LOG_ERROR("Client connection failed: %d", status);
    }

    /* Drop the reference taken when the connect started. If the client was
     * freed while the attempt was in flight this is the last one, so the
     * teardown happens here rather than in uvrpc_client_free. The guard keeps
     * the NULL branch above self-consistent: it must not dereference the
     * pointer it just declared unusable (a hold cannot exist without a
     * client to hold it). */
    if (client) {
        client_drop_connect_hold(client);
    }
}

/* The connection this client is holding has gone away.
 *
 * Nothing used to reach a client with this news. On the stream transports the
 * read callback's EOF branch reported only on the server side, behind an
 * is_server guard that is right about the teardown but swallowed the report
 * along with it; on the in-process two, a server's departure detached its
 * clients in silence, the only report there ever having gone the other way --
 * from a client leaving to its server. And uvrpc_client never subscribed to a
 * transport error callback either. So the cached is_connected outlived the
 * server, and a call made afterwards was accepted, written (the first write
 * after the peer's FIN succeeds) or handed to a transport with nowhere to
 * deliver, and left to time out -- for a server that was not there.
 *
 * The transport reports this from inside its own read callback or teardown,
 * where the client is provably alive: it owns the bus the transport belongs to,
 * and it is released only after uvbus_free() has released that transport. */
static void client_conn_closed(void* client_ctx, void* server_ctx) {
    (void)client_ctx;  /* the transport's own block; not what we key on */
    uvrpc_client_t* client = (uvrpc_client_t*)server_ctx;

    if (!client) return;

    UVRPC_LOG("client_conn_closed: client=%p", (void*)client);
    client->is_connected = 0;
}

/* Transport receive callback */
static void client_recv_callback(const uint8_t* data, size_t size, void* client_ctx, void* server_ctx) {
    (void)client_ctx;  /* Not used for client mode */
    uvrpc_client_t* client = (uvrpc_client_t*)server_ctx;

    UVRPC_LOG("Received %zu bytes", size);

    if (!client || !client->uvbus) {
        UVRPC_LOG("Invalid client or uvbus");
        return;
    }

    /* Get frame type */
    int frame_type = uvrpc_get_frame_type(data, size);
    
    UVRPC_LOG("Frame type: %d", frame_type);
    
    if (frame_type < 0) {
        UVRPC_LOG("Invalid frame type");
        return;
    }

    /* Response, more-to-come, or error. Anything else -- a Request frame
     * arriving at a client -- is not ours. */
    if (frame_type != UVRPC_FRAME_TYPE_RESPONSE &&
        frame_type != UVRPC_FRAME_TYPE_RESPONSE_MORE &&
        frame_type != UVRPC_FRAME_TYPE_RESPONSE_ERROR) {
        UVRPC_LOG("Not a response frame (type=%d), ignoring", frame_type);
        return;
    }

    /* Decode response frame */
    uint32_t msgid;
    const uint8_t* result = NULL;
    size_t result_size = 0;

    if (uvrpc_decode_response(data, size, &msgid, &result, &result_size) != UVRPC_OK) {
        return;
    }

    /* Find pending callback using direct indexing with bitmask */
    uint32_t idx = msgid & (client->max_pending_callbacks - 1);
    pending_callback_t* pending = client->pending_callbacks[idx];

    UVRPC_LOG("Received response: msgid=%u, idx=%u, pending=%p", msgid, idx, (void*)pending);

    /* Check if callback exists and matches msgid */
    if (pending && pending->msgid == msgid) {
        UVRPC_LOG("Found pending callback for msgid=%u (idx=%u)", msgid, idx);
        
        /* Create response structure. An error frame carries an int32 code and
         * the message text in the very bytes a result would occupy, so it has
         * to be read here or the caller gets a success holding raw error bytes.
         * The message lives in this frame, so it is copied into the response
         * struct's storage rather than pointed at. */
        uvrpc_response_t resp;
        resp.status = UVRPC_OK;
        resp.msgid = msgid;
        resp.error_code = 0;
        resp.error_message = NULL;
        resp.user_data = NULL;

        char error_text[256];
        if (frame_type == UVRPC_FRAME_TYPE_RESPONSE_ERROR) {
            int32_t code = UVRPC_ERROR;
            if (result_size >= sizeof(int32_t)) {
                memcpy(&code, result, sizeof(int32_t));
            }
            size_t message_len = result_size - sizeof(int32_t);
            if (result_size < sizeof(int32_t)) {
                message_len = 0;
            }
            if (message_len >= sizeof(error_text)) {
                message_len = sizeof(error_text) - 1;
            }
            if (message_len > 0) {
                memcpy(error_text, result + sizeof(int32_t), message_len);
            }
            error_text[message_len] = '\0';
            resp.status = code;
            resp.error_code = code;
            resp.error_message = error_text;
            /* The payload was the error, not an answer: there is no result. */
            result = NULL;
            result_size = 0;
        }
        resp.frame_type = frame_type;  // Store frame type for ResponseEnd detection

        /* Copy result data to avoid use-after-free */
        uint8_t* result_copy = NULL;
        if (result && result_size > 0) {
            result_copy = uvrpc_alloc(result_size);
            if (result_copy) {
                memcpy(result_copy, result, result_size);
            }
        }
        resp.result = result_copy;
        resp.result_size = result_size;
        if (result_size > 0 && !result_copy) {
            /* The frame carried an answer, but there was no memory to copy
             * it for the callback. Reporting OK with result == NULL and a
             * non-zero result_size is a pair no caller can honour: trusting
             * the size dereferences NULL, ignoring it silently loses the
             * answer. An allocation failure is not "there was no result". */
            resp.status = UVRPC_ERROR_NO_MEMORY;
            resp.error_code = UVRPC_ERROR_NO_MEMORY;
            resp.result_size = 0;
        }

        /* Call callback */
        if (pending->callback) {
            pending->callback(&resp, pending->ctx);
        }

        /* Free copied result AFTER callback returns */
        if (result_copy) {
            uvrpc_free(result_copy);
        }
/* Get frame type from the response data */
        int frame_type = -1;
        if (data && size > 0) {
            frame_type = uvrpc_get_frame_type(data, size);
        }

        /* Release the slot once the request is finished with it.
         *
         *   RESPONSE        - the last frame; done
         *   RESPONSE_ERROR  - also the last frame: an error is a complete
         *                     answer, so holding the slot would strand the quota
         *                     for the life of the client
         *   RESPONSE_MORE   - the stream continues, so the slot stays
         */
        if (frame_type == UVRPC_FRAME_TYPE_RESPONSE ||
            frame_type == UVRPC_FRAME_TYPE_RESPONSE_ERROR) {
            pending_slot_release(client, idx, pending);
        }    }

    /* NOTE: data is freed by the transport layer (uvbus_transport_tcp.c:181)
     * after the callback returns. Do NOT free it here to avoid double free. */
}

/* One rule for max_concurrent, shared by create() and the setter: the public
 * config struct can arrive without the setter, and a 0 there must mean the
 * documented default, not "unlimited". */
static int clamp_max_concurrent(int value) {
    return value > 0 ? value : UVRPC_MAX_CONCURRENT_REQUESTS;
}

/* Create client */
uvrpc_client_t* uvrpc_client_create(uvrpc_config_t* config) {
    if (!config || !config->loop || !config->address) return NULL;

    uvrpc_client_t* client = uvrpc_calloc(1, sizeof(uvrpc_client_t));
    if (!client) return NULL;

    client->loop = config->loop;
    client->address = uvrpc_strdup(config->address);
    if (!client->address) {
        uvrpc_free(client);
        return NULL;
    }
    client->is_connected = 0;
    client->user_connect_callback = NULL;
    client->user_connect_ctx = NULL;

    /* Initialize concurrency control. */
    client->max_concurrent = clamp_max_concurrent(config->max_concurrent);
    client->current_concurrent = 0;
    client->timeout_ms = config->timeout_ms;
    client->sweep_active_deadlines = 0;
    client->sweep_min_deadline_ms = UINT64_MAX;
    client->ref_count = 1;

    /* Initialize ring buffer with runtime size. The config struct is public,
     * so this value can arrive without uvrpc_config_set_max_pending_callbacks()
     * having seen it -- a zero-initialized struct leaves 0, and the mask then
     * becomes 0xFFFFFFFF while the array has zero slots. The setter already
     * falls back to the default for anything invalid; create() is the last
     * gate before the ring is indexed, so it applies the same rule. */
    int max_pending = config->max_pending_callbacks;
    if (max_pending < 64 || max_pending > UVRPC_MAX_PENDING_CALLBACKS ||
        (max_pending & (max_pending - 1)) != 0) {
        max_pending = UVRPC_DEFAULT_PENDING_CALLBACKS;
    }
    client->max_pending_callbacks = max_pending;
    
    /* Allocate ring buffer array */
    client->pending_callbacks = (pending_callback_t**)uvrpc_calloc(
        client->max_pending_callbacks, sizeof(pending_callback_t*));
    if (!client->pending_callbacks) {
        uvrpc_free(client->address);
        uvrpc_free(client);
        return NULL;
    }

    /* Initialize retry configuration */
    client->max_retries = 0;  /* Default: no retry */

    /* Create message ID generator with unique offset from config. msgid 0 is
     * reserved ("no id"): without a generator every request got 0 and the
     * second one collided with the first in the routing ring, so a client that
     * cannot route is reported as failed instead of handed out. */
    client->msgid_ctx = uvrpc_msgid_ctx_new();
    if (!client->msgid_ctx) {
        uvrpc_free(client->pending_callbacks);
        uvrpc_free(client->address);
        uvrpc_free(client);
        return NULL;
    }
    /* Use msgid_offset from config if set, otherwise use default offset */
    uint32_t offset = (config->msgid_offset > 0) ? config->msgid_offset : 1;
    uvrpc_msgid_ctx_set_start(client->msgid_ctx, offset);

    /* Create UVBus configuration */
    uvbus_config_t* bus_config = uvbus_config_new();
    if (!bus_config) {
        uvrpc_msgid_ctx_free(client->msgid_ctx);
        uvrpc_free(client->pending_callbacks);
        uvrpc_free(client->address);
        uvrpc_free(client);
        return NULL;
    }
    
    uvbus_config_set_loop(bus_config, config->loop);
    uvbus_config_set_loop_registry(bus_config, config->registry);
    
    /* Transport type is now uvbus_transport_type_t, no mapping needed */
    uvbus_config_set_transport(bus_config, config->transport);
    uvbus_config_set_address(bus_config, client->address);
    if (config->tls_enabled) {
        uvbus_config_set_tls(bus_config, &config->tls);
    }
    uvbus_config_set_recv_callback(bus_config, client_recv_callback, client);
    uvbus_config_set_connect_callback(bus_config, client_connect_callback, client);
    
    /* Create UVBus client */
    client->uvbus = uvbus_client_new(bus_config);
    if (!client->uvbus) {
        uvbus_config_free(bus_config);
        uvrpc_msgid_ctx_free(client->msgid_ctx);
        uvrpc_free(client->pending_callbacks);
        uvrpc_free(client->address);
        uvrpc_free(client);
        return NULL;
    }
    
    uvbus_config_free(bus_config);

    /* Told when the connection the transport is holding goes away. Without
     * this the client cannot tell a live server from one that has closed the
     * connection, and every call after that point is accepted and left to time
     * out. Same channel the server uses for its own connection accounting. */
    uvbus_set_conn_close_handler(client->uvbus, client_conn_closed, client);

    return client;
}

/* Close the transport block an earlier attempt left behind, so a new connect
 * does not overwrite it. No-op when there is nothing to close. */
static void connect_close_previous(uvrpc_client_t* client) {
    if (client->uvbus) {
        uvbus_disconnect(client->uvbus);
    }
}

/* Reserve the single connect attempt. Returns 0 when another one is already
 * in flight: its callback owns the client state until it runs, and a second
 * attempt would overwrite the transport's block under it. */
static int connect_begin(uvrpc_client_t* client) {
    if (client->is_connecting) {
        return 0;
    }
    client->is_connecting = 1;
    return 1;
}

/* Connect to server */
int uvrpc_client_connect(uvrpc_client_t* client) {
    if (!client || !client->uvbus) return UVRPC_ERROR_INVALID_PARAM;
    
    if (client->is_connected) return UVRPC_OK;
    if (!connect_begin(client)) return UVRPC_ERROR_INVALID_STATE;

    /* A failed earlier attempt -- or a connection that dropped -- can leave
     * the transport's block in place. */
    connect_close_previous(client);
    
    /* Hold the client until the connect callback has run: it carries
     * this pointer, and uvbus_connect is asynchronous on the socket
     * transports. Without this, connecting and then giving up frees the
     * client out from under the pending callback. */
    client->ref_count++;

    uvbus_error_t err = uvbus_connect(client->uvbus);
    if (err != UVBUS_OK) {
        /* The transport refused on the spot, so no callback is coming to drop
         * the hold taken just above. Leaving it means uvrpc_client_free()
         * stops one short of zero and the client is never destroyed. */
        client->is_connecting = 0;
        client_drop_connect_hold(client);
        /* An unusable address is the caller's argument, not the transport:
         * report it as such, the same code uvrpc_server_start() returns for
         * the same uvbus error. */
        return err == UVBUS_ERROR_INVALID_PARAM
                   ? UVRPC_ERROR_INVALID_PARAM
                   : UVRPC_ERROR_TRANSPORT;
    }
    
    /* Note: is_connected will be set in the async callback */
    return UVRPC_OK;
}

/* Connect to server with callback */
int uvrpc_client_connect_with_callback(uvrpc_client_t* client,
                                         uvrpc_connect_callback_t callback, void* ctx) {
    UVRPC_LOG_DEBUG("connect_with_callback: client=%p, ctx=%p",
            (void*)client, ctx);

    if (!client || !client->uvbus) return UVRPC_ERROR_INVALID_PARAM;

    if (client->is_connected) {
        /* Already connected: the callback is the caller's report that the
         * connection it asked for exists. Returning OK without running it
         * leaves a caller that checks the return code waiting forever for a
         * report that cannot come (docs: "run something once connected"). */
        if (callback) callback(0, ctx);
        return UVRPC_OK;
    }
    if (!connect_begin(client)) return UVRPC_ERROR_INVALID_STATE;

    /* See uvrpc_client_connect(): a stale attempt is closed, not overwritten. */
    connect_close_previous(client);

    /* Store user callback */
    client->user_connect_callback = callback;
    client->user_connect_ctx = ctx;

    /* Update UVBus config and transport callbacks */
    uvbus_t* uvbus = client->uvbus;
    uvbus->config.connect_cb = client_connect_callback;
    uvbus->config.callback_ctx = client;

    /* Also update transport callbacks directly for INPROC */
    if (uvbus->transport) {
        uvbus->transport->connect_cb = client_connect_callback;
        uvbus->transport->callback_ctx = client;
    }

    /* Hold the client until the connect callback has run: it carries
     * this pointer, and uvbus_connect is asynchronous on the socket
     * transports. Without this, connecting and then giving up frees the
     * client out from under the pending callback. */
    client->ref_count++;

    uvbus_error_t err = uvbus_connect(uvbus);
    if (err != UVBUS_OK) {
        UVRPC_LOG_ERROR("uvbus_connect failed: %d", err);
        /* This attempt is over and its callback was armed for it only: no
         * callback is coming, so leaving the pair stored would let the next
         * connect on this client invoke it -- with a ctx its owner was
         * entitled to free once this call returned an error. Cleared before
         * the hold is dropped, because that drop may be the last reference. */
        client->user_connect_callback = NULL;
        client->user_connect_ctx = NULL;
        client->is_connecting = 0;
        /* No callback is coming, so the hold taken just above has to be
         * dropped here -- same reason as uvrpc_client_connect() above. */
        client_drop_connect_hold(client);
        return err == UVBUS_ERROR_INVALID_PARAM
                   ? UVRPC_ERROR_INVALID_PARAM
                   : UVRPC_ERROR_TRANSPORT;
    }

    UVRPC_LOG_DEBUG("uvbus_connect returned OK");
    /* Note: is_connected will be set in the async callback */
    return UVRPC_OK;
}

/* Disconnect from server */
void uvrpc_client_disconnect(uvrpc_client_t* client) {
    if (!client) return;

    connect_close_previous(client);

    client->is_connected = 0;
}

/* Free client */
/* Release one reference; the last one performs the teardown. */
void uvrpc_client_free(uvrpc_client_t* client) {
    if (!client) return;

    uvrpc_client_disconnect(client);

    if (--client->ref_count == 0) {
        client_destroy(client);
    }
}

static void client_destroy(uvrpc_client_t* client) {
    if (!client) return;

    uvrpc_client_disconnect(client);

    /* Free UVBus */
    if (client->uvbus) {
        uvbus_free(client->uvbus);
    }

    /* Free message ID context */
    if (client->msgid_ctx) {
        uvrpc_msgid_ctx_free(client->msgid_ctx);
    }

    client->is_connected = 0;

    /* Free all pending callbacks from ring buffer array. Go through cleanup
     * so a callback's owner can release resources attached to its ctx even
     * when the response never arrived. */
    for (int i = 0; i < client->max_pending_callbacks; i++) {
        if (client->pending_callbacks[i]) {
            cleanup_pending_callback(client->pending_callbacks[i]);
            client->pending_callbacks[i] = NULL;
        }
    }
    
    /* Free ring buffer array itself */
    if (client->pending_callbacks) {
        uvrpc_free(client->pending_callbacks);
        client->pending_callbacks = NULL;
    }

    uvrpc_free(client->address);
    uvrpc_free(client);
}

/* Get event loop */
uv_loop_t* uvrpc_client_get_loop(uvrpc_client_t* client) {
    if (!client) return NULL;
    return client->loop;
}

/* Set context */
void uvrpc_client_set_context(uvrpc_client_t* client, uvrpc_context_t* ctx) {
    if (client) {
        client->ctx = ctx;
    }
}

/* Get context */
uvrpc_context_t* uvrpc_client_get_context(uvrpc_client_t* client) {
    return client ? client->ctx : NULL;
}

/* Set max retries */
int uvrpc_client_set_max_retries(uvrpc_client_t* client, int max_retries) {
    if (!client) return UVRPC_ERROR_INVALID_PARAM;
    if (max_retries < 0) return UVRPC_ERROR_INVALID_PARAM;
    client->max_retries = max_retries;
    return UVRPC_OK;
}

/* Get max retries */
int uvrpc_client_get_max_retries(uvrpc_client_t* client) {
    if (!client) return 0;
    return client->max_retries;
}

/* Call remote method without retry (internal) */
static int uvrpc_client_call_no_retry_internal(uvrpc_client_t* client, const char* method,
                                                const uint8_t* params, size_t params_size,
                                                uvrpc_callback_t callback, void* ctx,
                                                void (*release)(void* ctx)) {
    if (!client || !method) return UVRPC_ERROR_INVALID_PARAM;
    
    UVRPC_LOG("Calling method '%s', is_connected=%d", method, client->is_connected);
    
    if (!client->is_connected) {
        UVRPC_LOG("Not connected!");
        return UVRPC_ERROR_NOT_CONNECTED;
    }
    
    /* Generate message ID using context */
    uint32_t msgid = uvrpc_msgid_next(client->msgid_ctx);
    
    UVRPC_LOG("Generated msgid=%u", msgid);
    
    /* Encode request */
    uint8_t* req_data = NULL;
    size_t req_size = 0;
    
    int encode_status = uvrpc_encode_request(msgid, method, params, params_size,
                                              &req_data, &req_size);
    if (encode_status != UVRPC_OK) {
        UVRPC_LOG("Failed to encode request: %d", encode_status);
        return encode_status;
    }
    
    UVRPC_LOG("Encoded request: %zu bytes", req_size);
    
    /* Register callback using direct indexing */
    uint32_t idx = 0;
    int slot_taken = 0;
    if (callback) {
        /* One in-flight request == one registered pending callback, so the
         * concurrency quota is checked wherever a slot is taken. */
        /* Reclaim anything already past its deadline first, so an
         * expired slot is returned rather than counted against the quota
         * and reported as RATE_LIMITED. */
        sweep_expired_pending(client);

        if (client->max_concurrent > 0 &&
            client->current_concurrent + 1 > client->max_concurrent) {
            uvrpc_free_encoded(req_data);
            return UVRPC_ERROR_RATE_LIMITED;
        }

        pending_callback_t* pending = uvrpc_calloc(1, sizeof(pending_callback_t));
        if (!pending) {
            uvrpc_free_encoded(req_data);
            return UVRPC_ERROR_NO_MEMORY;
        }

        pending->msgid = msgid;
        pending->deadline_ms = client->timeout_ms > 0
                                 ? monotonic_ms() + (uint64_t)client->timeout_ms
                                 : 0;
        pending->callback = callback;
        pending->ctx = ctx;
        pending->release = release;

        /* Direct indexing with bitmask - O(1) */
        idx = msgid & (client->max_pending_callbacks - 1);
        if (client->pending_callbacks[idx] != NULL) {
            /* Slot is occupied by a live entry - the ring buffer is effectively
             * full. Do NOT block the event loop; let the caller back off. */
            uvrpc_free(pending);
            uvrpc_free_encoded(req_data);
            return UVRPC_ERROR_CALLBACK_LIMIT;
        }
        pending_slot_take(client, idx, pending);
        slot_taken = 1;
    }

    /* Send request (must be after callback registration to avoid race conditions) */
    if (client->uvbus) {
        UVRPC_LOG("Sending %zu bytes via uvbus...", req_size);
        
        uvbus_error_t send_err = uvbus_send(client->uvbus, req_data, req_size);
        
        UVRPC_LOG("uvbus_send returned: %d", send_err);
        
        if (send_err != UVBUS_OK) {
            /* Send failed - roll back the slot we took. The ownership check also
             * covers a transport that completed the round trip synchronously and
             * already released the slot. */
            if (slot_taken && client->pending_callbacks[idx] &&
                client->pending_callbacks[idx]->msgid == msgid) {
                pending_slot_release(client, idx, client->pending_callbacks[idx]);
            }
            uvrpc_free_encoded(req_data);

            if (send_err == UVBUS_ERROR_BUFFER_FULL) {
                return UVRPC_ERROR_TRANSPORT_BUSY;
            }
            return UVRPC_ERROR_TRANSPORT;
        }
        
        UVRPC_LOG("Send successful");
    }

    uvrpc_free_encoded(req_data);
    
    return UVRPC_OK;
}

/* Call remote method with retry */
int uvrpc_client_call(uvrpc_client_t* client, const char* method,
                       const uint8_t* params, size_t params_size,
                       uvrpc_callback_t callback, void* ctx) {
    if (!client || !method) return UVRPC_ERROR_INVALID_PARAM;
    
    /* If retry is disabled, call directly */
    if (client->max_retries <= 0) {
        return uvrpc_client_call_no_retry_internal(client, method, params, params_size, callback, ctx, NULL);
    }
    
    /* Retry logic - just retry without running event loop */
    /* The event loop is driven externally, retries will be handled naturally.
     * max_retries counts retries after the first attempt, as include/uvrpc.h
     * documents it and as uvrpc_async_retry implements it (attempt <=
     * max_retries). The old do/while counted attempts, so max_retries = 1
     * retried nothing at all and max_retries = N meant N attempts, not N+1. */
    int ret = UVRPC_ERROR;
    for (int attempt = 0; attempt <= client->max_retries; attempt++) {
        ret = uvrpc_client_call_no_retry_internal(client, method, params, params_size, callback, ctx, NULL);
        if (ret == UVRPC_OK) {
            break;  /* Success - exit retry loop */
        }
    }

    return ret;
}

/* Internal: call with a release hook owned by the pending slot. */
int uvrpc_client_call_with_release(uvrpc_client_t* client, const char* method,
                                   const uint8_t* params, size_t params_size,
                                   uvrpc_callback_t callback, void* ctx,
                                   void (*release)(void* ctx)) {
    return uvrpc_client_call_no_retry_internal(client, method, params, params_size,
                                               callback, ctx, release);
}

/* Release the slot registered for `ctx`, if it is still there. The slot's
 * release hook runs exactly once, as on a received response. */
void uvrpc_client_cancel_pending(uvrpc_client_t* client, void* ctx) {
    if (!client || !ctx) return;
    for (int i = 0; i < client->max_pending_callbacks; i++) {
        pending_callback_t* pending = client->pending_callbacks[i];
        if (pending && pending->ctx == ctx) {
            pending_slot_release(client, (uint32_t)i, pending);
        }
    }
}

/* Call remote method without retry (public API) */
int uvrpc_client_call_no_retry(uvrpc_client_t* client, const char* method,
                                const uint8_t* params, size_t params_size,
                                uvrpc_callback_t callback, void* ctx) {
    return uvrpc_client_call_no_retry_internal(client, method, params, params_size, callback, ctx, NULL);
}

/* Call RPC method with oneway mode (zero overhead: no callback, no response) */
int uvrpc_client_call_oneway(uvrpc_client_t* client, const char* method,
                              const uint8_t* params, size_t params_size) {
    if (!client || !method) return UVRPC_ERROR_INVALID_PARAM;
    
    if (!client->is_connected) {
        return UVRPC_ERROR_NOT_CONNECTED;
    }
    
    /* Generate message ID */
    uint32_t msgid = uvrpc_msgid_next(client->msgid_ctx);
    
    /* Encode request */
    uint8_t* req_data = NULL;
    size_t req_size = 0;
    
    int encode_status = uvrpc_encode_request(msgid, method, params, params_size,
                                              &req_data, &req_size);
    if (encode_status != UVRPC_OK) {
        return encode_status;
    }
    
    /* Send immediately */
    if (client->uvbus) {
        uvbus_error_t send_err = uvbus_send(client->uvbus, req_data, req_size);
        if (send_err != UVBUS_OK) {
            uvrpc_free_encoded(req_data);
            if (send_err == UVBUS_ERROR_BUFFER_FULL) {
                return UVRPC_ERROR_TRANSPORT_BUSY;
            }
            return UVRPC_ERROR_TRANSPORT;
        }
    }
    
    uvrpc_free_encoded(req_data);
    
    return UVRPC_OK;
}

/* Free response */
void uvrpc_response_free(uvrpc_response_t* resp) {
    if (!resp) return;
    /* Note: error and result point to frame data, don't free them here */
}

/* Set max concurrent requests */
int uvrpc_client_set_max_concurrent(uvrpc_client_t* client, int max_concurrent) {
    if (!client) return UVRPC_ERROR_INVALID_PARAM;
    client->max_concurrent = clamp_max_concurrent(max_concurrent);
    return UVRPC_OK;
}

/* Set the request deadline */
int uvrpc_client_set_timeout(uvrpc_client_t* client, int timeout_ms) {
    if (!client) return UVRPC_ERROR_INVALID_PARAM;
    client->timeout_ms = (timeout_ms > 0) ? timeout_ms : 0;
    return UVRPC_OK;
}

/* Get pending request count */
int uvrpc_client_get_pending_count(uvrpc_client_t* client) {
    if (!client) return 0;
    return client->current_concurrent;
}

/* Batch call - send multiple requests efficiently */
int uvrpc_client_call_batch(uvrpc_client_t* client,
                             const char** methods,
                             const uint8_t** params_array,
                             size_t* params_sizes,
                             uvrpc_callback_t* callbacks,
                             void** contexts,
                             int count) {
    if (!client || !methods || !params_array || !params_sizes || !callbacks || !contexts) {
        return UVRPC_ERROR_INVALID_PARAM;
    }

    if (!client->is_connected) {
        return UVRPC_ERROR_NOT_CONNECTED;
    }

    if (count <= 0) {
        return UVRPC_ERROR_INVALID_PARAM;
    }

    /* Entries registered and sent so far. A refusal after the first one has to
     * undo all of them: the caller is told the batch failed, so nothing of it
     * may stay in flight or hold a slot. */
    int registered = 0;

    /* Check concurrency limit. Expired slots are reclaimed first, exactly as
     * the single-call path does: without the sweep an expired request still
     * counted against the quota and the whole batch was refused with
     * RATE_LIMITED even though nothing was actually in flight. The batch only
     * needs as many slots as it has callback entries: an entry with callbacks
     * [i] == NULL is fire-and-forget and registers nothing, the same rule the
     * single-call path applies to oneway requests. */
    if (client->timeout_ms > 0) sweep_expired_pending(client);
    int quota_needed = 0;
    for (int i = 0; i < count; i++) {
        if (callbacks[i]) {
            quota_needed++;
        }
    }
    if (client->max_concurrent > 0 &&
        (client->current_concurrent + quota_needed) > client->max_concurrent) {
        return UVRPC_ERROR_RATE_LIMITED;
    }

    /* Validate every element BEFORE sending anything. A null method found
     * halfway used to return with the batch's earlier entries already
     * registered and sent: their slots stayed taken until a response (or the
     * deadline) released them, and the caller was told the whole batch
     * failed. One bad element now refuses the batch untouched, matching the
     * all-or-nothing quota check above. A slot collision cannot be predicted
     * here (the ring is indexed by msgid, which the send loop below allocates),
     * so that case is still detected in the loop and reported as
     * CALLBACK_LIMIT. */
    for (int i = 0; i < count; i++) {
        if (!methods[i]) {
            return UVRPC_ERROR_INVALID_PARAM;
        }
    }

    /* Send all requests. The entries this call registered, oldest first, so a
     * refusal partway can release exactly them -- never a slot a response
     * already completed and a later call reused. */
    uint32_t sent_msgids[64];
    uint32_t* sent = count <= 64 ? sent_msgids
                                : (uint32_t*)uvrpc_alloc(sizeof(uint32_t) * count);
    if (!sent) {
        return UVRPC_ERROR_NO_MEMORY;
    }

    for (int i = 0; i < count; i++) {

        /* Generate message ID */
        uint32_t msgid = uvrpc_msgid_next(client->msgid_ctx);

        /* Encode request */
        uint8_t* req_data = NULL;
        size_t req_size = 0;

        int encode_status = uvrpc_encode_request(msgid, methods[i], params_array[i],
                                                  params_sizes[i], &req_data, &req_size);
        if (encode_status != UVRPC_OK) {
            return call_batch_refuse(client, sent, sent_msgids, registered, encode_status);
        }

        /* Register callback. No sweep here: the pre-flight pass above already
         * reclaimed expired slots, and nothing ran since that could expire a
         * new one. */
        if (callbacks[i]) {
            pending_callback_t* pending = uvrpc_calloc(1, sizeof(pending_callback_t));
            if (!pending) {
                uvrpc_free_encoded(req_data);
                return call_batch_refuse(client, sent, sent_msgids, registered, UVRPC_ERROR_NO_MEMORY);
            }

            /* Direct indexing with bitmask - O(1). A live entry here means the
             * ring is full; the pre-flight pass cannot see this, and the batch
             * is reported as failed with its earlier frames already out. */
            uint32_t idx = msgid & (client->max_pending_callbacks - 1);
            if (client->pending_callbacks[idx] != NULL) {
                uvrpc_free(pending);
                uvrpc_free_encoded(req_data);
                return call_batch_refuse(client, sent, sent_msgids, registered, UVRPC_ERROR_CALLBACK_LIMIT);
            }

            pending->msgid = (uint32_t)msgid;
            pending->deadline_ms = client->timeout_ms > 0
                                     ? monotonic_ms() + (uint64_t)client->timeout_ms
                                     : 0;
            pending->callback = callbacks[i];
            pending->ctx = contexts[i];
            pending_slot_take(client, idx, pending);
        }

        /* Send request */
        if (client->uvbus) {
            uvbus_error_t send_err = uvbus_send(client->uvbus, req_data, req_size);
            if (send_err != UVBUS_OK) {
                /* Roll back this entry's slot so a dropped send does not leak a
                 * pending callback that no response will ever release. */
                uint32_t idx = msgid & (client->max_pending_callbacks - 1);
                if (callbacks[i] && client->pending_callbacks[idx] &&
                    client->pending_callbacks[idx]->msgid == msgid) {
                    pending_slot_release(client, idx,
                                         client->pending_callbacks[idx]);
                }
                uvrpc_free_encoded(req_data);
                return call_batch_refuse(client, sent, sent_msgids, registered, (send_err == UVBUS_ERROR_BUFFER_FULL) ? UVRPC_ERROR_TRANSPORT_BUSY : UVRPC_ERROR_TRANSPORT);
            }
        }

        if (callbacks[i]) {
            sent[registered++] = msgid;
        }
        uvrpc_free_encoded(req_data);
    }

    if (sent != sent_msgids) uvrpc_free(sent);
    return UVRPC_OK;
}

