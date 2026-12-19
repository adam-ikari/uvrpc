/*
 * A refusal has to reach the client as a refusal.
 *
 * When a server will not take a client on, it answers with an error frame --
 * UVRPC_FRAME_TYPE_RESPONSE_ERROR, type 3 -- whose payload is an int32 code
 * followed by the message bytes. uvrpc_encode_error() builds exactly that, and
 * uvrpc_request_send_response() uses it for every failure it reports.
 *
 * The server's own refusal, the one it sends when it is full, did not. It
 * hand-built a frame and tagged it type 1, UVRPC_FRAME_TYPE_RESPONSE, the type
 * that says "here is your result". So a client that was refused was told
 * UVRPC_OK, and what arrived as its result was the raw [code, length, message]
 * the refusal had assembled. A caller could not tell a refusal from an answer,
 * which is the only thing a refusal is for.
 *
 * Two things close the door, and this covers both on all five transports:
 *
 *   - the server is full (max_clients reached); and
 *   - the server has been stopped. uvrpc_server_stop() is documented as
 *     "Stops accepting new connections but allows existing connections to
 *     complete", and is_running, the flag it set, was read in exactly one
 *     place: the early return at the top of uvrpc_server_start(), which exists
 *     to make a second start a no-op. Nothing consulted it while serving, so a
 *     stopped server kept listening and kept answering -- the flag's only
 *     observable effect was to let the next start try to listen again.
 *
 * In both cases:
 *
 *   - the client that cannot get in must come back with the matching error
 *     code -- UVRPC_ERROR_MAX_CLIENTS or UVRPC_ERROR_INVALID_STATE -- rather
 *     than UVRPC_OK;
 *   - the client that is already in must keep being served, because a refusal
 *     that took the whole server down with it would be a worse bug than the
 *     one being fixed.
 *
 * A stopped server is still bound, so the port is not released: the documented
 * promise is about admitting sessions, not about the socket.
 * uvrpc_server_free() is still what closes the listener.
 *
 * Run: ctest -R refusals
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <uv.h>

#include "uvrpc.h"
#include "uvbus.h"
#include "../free_port.h"

#define WATCHDOG_MS 60000
#define MAX_TURNS 400

/* Synchronous send refusals, for the retry path. The wrapper is inert until a
 * case arms it, so every other case in this binary runs unchanged. */
static int fail_sends;
static int send_attempts;

uvbus_error_t __real_uvbus_send(uvbus_t* bus, const uint8_t* data, size_t size);

uvbus_error_t __wrap_uvbus_send(uvbus_t* bus, const uint8_t* data, size_t size) {
    send_attempts++;
    if (fail_sends > 0) {
        fail_sends--;
        return UVBUS_ERROR_BUFFER_FULL;
    }
    return __real_uvbus_send(bus, data, size);
}

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void watchdog_cb(uv_timer_t* timer) {
    uv_stop(uv_handle_get_loop((uv_handle_t*)timer));
    printf("FAIL: run exceeded %d ms\n", WATCHDOG_MS);
    failures++;
    _exit(1);
}

static void echo_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
    uvrpc_request_free(req);
}

static int responses;
static int last_status;
static int last_error_code;

static void on_response(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    responses++;
    last_status = resp->status;
    last_error_code = resp->error_code;
    uvrpc_response_free(resp);
}

static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
}

/* Pump until `want` responses have arrived or the budget runs out. The budget
 * is what makes a client that is left hanging observable: it fails the check
 * afterwards instead of spinning here. */
static int pump_until(uv_loop_t* loop, int want) {
    for (int i = 0; i < MAX_TURNS && responses < want; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
    for (int i = 0; i < 5; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
    return responses;
}

typedef enum {
    REFUSAL_FULL,     /* the door is closed by max_clients */
    REFUSAL_STOPPED,  /* the door is closed by uvrpc_server_stop() */
} refusal_kind;

typedef struct {
    const char* name;
    uvbus_transport_type_t transport;
    /* A pointer, not an array: an array member initialised from a char*
     * variable takes only the first element and truncates the pointer. */
    const char* address;
} transport_case;

static uvrpc_config_t* make_config(uv_loop_t* loop,
                                   uvbus_loop_registry_t* registry,
                                   const transport_case* tc) {
    uvrpc_config_t* cfg = uvrpc_config_new();
    cfg = uvrpc_config_set_loop(cfg, loop);
    cfg = uvrpc_config_set_loop_registry(cfg, registry);
    cfg = uvrpc_config_set_address(cfg, tc->address);
    cfg = uvrpc_config_set_transport(cfg, tc->transport);
    return cfg;
}

/* uvrpc_client_call() with max_retries > 0 re-sends when the send fails. The
 * first attempt already put its frame on the wire and took its pending slot,
 * so a retry is a second frame -- and the server runs the handler twice --
 * for one caller request. uvrpc_client_call_no_retry() is the documented way
 * to say "send once". The two entry points are otherwise the same function,
 * so the difference is pinned by counting handler runs server-side. */
static int retry_served;
static void retry_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    retry_served++;
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
    uvrpc_request_free(req);
}

static void run_retry_case(uv_loop_t* loop, uvbus_loop_registry_t* registry,
                           const transport_case* tc) {
    printf(" %-8s\n", tc->name);
    uvrpc_config_t* scfg = make_config(loop, registry, tc);
    uvrpc_server_t* server = uvrpc_server_create(scfg);
    uvrpc_config_free(scfg);
    check(server != NULL, "retry-case server created");
    if (!server) return;
    uvrpc_server_register(server, "count", retry_handler, NULL);
    check(uvrpc_server_start(server) == UVRPC_OK, "retry-case server started");
    pump(loop, 20);

    uvrpc_config_t* ccfg = make_config(loop, registry, tc);
    uvrpc_client_t* client = uvrpc_client_create(ccfg);
    uvrpc_config_free(ccfg);
    check(client != NULL, "retry-case client created");
    if (!client) { uvrpc_server_free(server); return; }
    check(uvrpc_client_connect(client) == UVRPC_OK, "retry-case client connected");
    pump(loop, 40);

    /* The no-retry entry point sends exactly one frame per call. */
    retry_served = 0;
    responses = 0;
    check(uvrpc_client_call_no_retry(client, "count", NULL, 0, on_response, NULL) == UVRPC_OK,
          "no_retry call accepted");
    pump_until(loop, 1);
    check(retry_served == 1, "no_retry sent exactly one frame");
    check(responses == 1, "no_retry got one response");

    /* The retrying entry point with retries enabled must still deliver a
     * normal call exactly once: a retry on success would double the handler
     * runs, and max_retries > 0 is the only configuration where that could
     * happen. */
    check(uvrpc_client_set_max_retries(client, 3) == UVRPC_OK, "retries set to 3");
    retry_served = 0;
    responses = 0;
    check(uvrpc_client_call(client, "count", NULL, 0, on_response, NULL) == UVRPC_OK,
          "retrying call accepted");
    pump_until(loop, 1);
    check(retry_served == 1, "a successful call is sent once even with retries on");
    check(responses == 1, "the retrying call got one response");

    /* A failed send is retried, and max_retries counts retries after the
     * first attempt -- the meaning include/uvrpc.h documents and the one
     * uvrpc_async_retry implements (attempt <= max_retries). The old sync
     * loop was a do/while over attempts, so max_retries = 1 retried nothing
     * and max_retries = N gave N attempts instead of N+1. Every send fails
     * here, so the number of attempts is the number of calls into uvbus. */
    check(uvrpc_client_set_max_retries(client, 2) == UVRPC_OK, "retries set to 2");
    retry_served = 0;
    responses = 0;
    send_attempts = 0;
    fail_sends = 1000;
    int exhausted = uvrpc_client_call(client, "count", NULL, 0, on_response, NULL);
    fail_sends = 0;
    check(exhausted == UVRPC_ERROR_TRANSPORT_BUSY,
          "an exhausted retry reports the last transport error");
    check(send_attempts == 3, "one attempt plus max_retries retries");
    check(retry_served == 0, "nothing was delivered while every send failed");
    check(uvrpc_client_get_pending_count(client) == 0,
          "every refused attempt returned its slot");

    /* A batch whose send fails partway has the same rollback duty: the entry
     * that failed is registered but was never sent, and the caller is told
     * the whole batch failed. */
    check(uvrpc_client_set_max_retries(client, 0) == UVRPC_OK, "retries off");
    int pending_before = uvrpc_client_get_pending_count(client);
    send_attempts = 0;
    fail_sends = 1;  /* the first entry's send fails after it registered */
    const char* batch_methods[2] = {"count", "count"};
    const uint8_t* batch_params[2] = {NULL, NULL};
    size_t batch_sizes[2] = {0, 0};
    uvrpc_callback_t batch_callbacks[2] = {on_response, on_response};
    void* batch_contexts[2] = {NULL, NULL};
    int batch_rc = uvrpc_client_call_batch(client, batch_methods, batch_params,
                                           batch_sizes, batch_callbacks,
                                           batch_contexts, 2);
    fail_sends = 0;
    check(batch_rc == UVRPC_ERROR_TRANSPORT_BUSY,
          "a failed batch send is reported as busy");
    check(uvrpc_client_get_pending_count(client) == pending_before,
          "the failed batch returned the slot it had taken");

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    pump(loop, 20);
}

/* Returns 0 on success, with `reason` naming the first thing that went wrong. */
static int run_case(uv_loop_t* loop, uvbus_loop_registry_t* registry,
                    const transport_case* tc, refusal_kind kind,
                    const char** reason) {
    static const char ping[] = "ping";
    const int expect = (kind == REFUSAL_STOPPED) ? UVRPC_ERROR_INVALID_STATE
                                                 : UVRPC_ERROR_MAX_CLIENTS;
    const char* door = (kind == REFUSAL_STOPPED) ? "stopped" : "full";
    int got_in_first = 0;
    int refused_responses = 0;
    int refused_status = 0;
    int refused_error_code = 0;
    int got_in_second = 0;
    uvrpc_client_t* inside = NULL;
    uvrpc_client_t* outside = NULL;

    uvrpc_config_t* scfg = make_config(loop, registry, tc);
    if (kind == REFUSAL_FULL) {
        /* One client is all this server will take. */
        scfg = uvrpc_config_set_max_clients(scfg, 1);
    }
    uvrpc_server_t* server = uvrpc_server_create(scfg);
    uvrpc_config_free(scfg);
    if (!server) {
        *reason = "server_create returned NULL";
        return 0;
    }

    uvrpc_server_register(server, "ping", echo_handler, NULL);
    if (uvrpc_server_start(server) != UVRPC_OK) {
        *reason = "server_start did not return UVRPC_OK";
        uvrpc_server_free(server);
        return 0;
    }

    uvrpc_config_t* ccfg = make_config(loop, registry, tc);

    inside = uvrpc_client_create(ccfg);
    if (!inside) {
        *reason = "client_create returned NULL";
        uvrpc_config_free(ccfg);
        uvrpc_server_free(server);
        return 0;
    }
    if (uvrpc_client_connect(inside) != UVRPC_OK) {
        *reason = "the first client could not connect";
        goto done;
    }
    /* The socket transports connect asynchronously; only the in-process two
     * run their callback before uvbus_connect() returns. */
    pump(loop, 40);

    /* Speak once, so the server counts it and the gate has something to
     * measure. This is also why the later check is comparing like with like
     * and not just watching a client that never worked. */
    responses = 0;
    last_status = 12345;
    if (uvrpc_client_call(inside, "ping", (const uint8_t*)ping, sizeof(ping),
                          on_response, NULL) != UVRPC_OK) {
        *reason = "the first client could not call";
        goto done;
    }
    if (pump_until(loop, 1) != 1) {
        *reason = "the running server did not answer the first client";
        goto done;
    }
    got_in_first = last_status;

    /* Shut the door, by whichever means this case is about. */
    if (kind == REFUSAL_STOPPED) {
        uvrpc_server_stop(server);
    }

    /* A client that turns up now is out. */
    outside = uvrpc_client_create(ccfg);
    if (!outside) {
        *reason = "the second client could not be created";
        goto done;
    }
    if (uvrpc_client_connect(outside) != UVRPC_OK) {
        *reason = "the second client could not reach the transport";
        goto done;
    }
    pump(loop, 40);

    responses = 0;
    last_status = 12345;
    last_error_code = 12345;
    if (uvrpc_client_call(outside, "ping", (const uint8_t*)ping, sizeof(ping),
                          on_response, NULL) != UVRPC_OK) {
        *reason = "the second client could not call";
        goto done;
    }
    refused_responses = pump_until(loop, 1);
    refused_status = last_status;
    refused_error_code = last_error_code;

    /* The client that was already in still has to be served. */
    responses = 0;
    last_status = 12345;
    if (uvrpc_client_call(inside, "ping", (const uint8_t*)ping, sizeof(ping),
                          on_response, NULL) != UVRPC_OK) {
        *reason = "the first client could not call again";
        goto done;
    }
    if (pump_until(loop, 1) != 1) {
        *reason = "refusing one client cut off the client that was already in";
        goto done;
    }
    got_in_second = last_status;

    if (got_in_first != UVRPC_OK) {
        *reason = "the running server answered the first client with an error";
        goto done;
    }
    if (refused_responses != 1) {
        *reason = "the client that could not get in was left without any answer";
        goto done;
    }
    if (refused_status == UVRPC_OK) {
        *reason = (kind == REFUSAL_STOPPED)
            ? "a stopped server answered the client it turned away with UVRPC_OK"
            : "a full server answered the client it refused with UVRPC_OK";
        goto done;
    }
    if (refused_status != expect || refused_error_code != expect) {
        *reason = (kind == REFUSAL_STOPPED)
            ? "the refusal did not arrive as UVRPC_ERROR_INVALID_STATE"
            : "the refusal did not arrive as UVRPC_ERROR_MAX_CLIENTS";
        goto done;
    }
    if (got_in_second != UVRPC_OK) {
        *reason = "the refusal changed the answer to the client that was in";
        goto done;
    }

    printf("  %-9s %-7s in=%d out=%d/%d in-again=%d\n",
           tc->name, door, got_in_first, refused_status, refused_error_code,
           got_in_second);

done:
    if (outside) uvrpc_client_free(outside);
    if (inside) uvrpc_client_free(inside);
    uvrpc_config_free(ccfg);
    uvrpc_server_free(server);
    return *reason[0] == '\0';
}

int main(void) {
    uv_loop_t loop = {0};
    uv_timer_t watchdog;
    char ipc_addr[128];
    char tcp_addr[64];
    char udp_addr[64];

    setvbuf(stdout, NULL, _IONBF, 0);

    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        return 1;
    }

    uv_timer_init(&loop, &watchdog);
    uv_timer_start(&watchdog, watchdog_cb, WATCHDOG_MS, 0);
    uv_unref((uv_handle_t*)&watchdog);

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    check(registry != NULL, "registry created");
    if (!registry) return 1;

    snprintf(ipc_addr, sizeof(ipc_addr), "ipc:///tmp/uvrpc_refusals_%d.sock",
             (int)getpid());
    snprintf(tcp_addr, sizeof(tcp_addr), "tcp://127.0.0.1:%d",
             acceptance_free_port());
    snprintf(udp_addr, sizeof(udp_addr), "udp://127.0.0.1:%d",
             acceptance_free_port());

    transport_case cases[] = {
        {"INPROC",   UVBUS_TRANSPORT_INPROC,   "inproc://uvrpc_refusals"},
        {"SAMELOOP", UVBUS_TRANSPORT_SAMELOOP, "sameloop://uvrpc_refusals"},
        {"TCP",      UVBUS_TRANSPORT_TCP,      tcp_addr},
        {"UDP",      UVBUS_TRANSPORT_UDP,      udp_addr},
        {"IPC",      UVBUS_TRANSPORT_IPC,      ipc_addr},
    };
    const int case_count = (int)(sizeof(cases) / sizeof(cases[0]));
    const refusal_kind kinds[] = {REFUSAL_FULL, REFUSAL_STOPPED};

    printf("closing the door on a client, and what that client is told\n");

    for (int i = 0; i < case_count; i++) {
        for (int k = 0; k < (int)(sizeof(kinds) / sizeof(kinds[0])); k++) {
            const char* reason = "";
            if (!run_case(&loop, registry, &cases[i], kinds[k], &reason)) {
                printf("FAIL: %s/%s: %s\n", cases[i].name,
                       kinds[k] == REFUSAL_STOPPED ? "stopped" : "full", reason);
                failures++;
            }
        }
    }

    printf("retry semantics\n");
    for (int i = 0; i < case_count; i++) {
        run_retry_case(&loop, registry, &cases[i]);
    }

    uvbus_loop_registry_free(registry);
    uv_close((uv_handle_t*)&watchdog, NULL);

    for (int i = 0; i < 200 && uv_loop_alive(&loop); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }

    check(uv_loop_close(&loop) == 0,
          "uv_loop_close did not return 0 -- a handle was never closed");

    if (failures) {
        printf("\nrefusals: %d failure(s)\n", failures);
        return 1;
    }
    printf("\nrefusals: OK\n");
    return 0;
}
