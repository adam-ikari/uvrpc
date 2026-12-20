/*
 * A stream read that would overrun the 256 KB frame buffer has to close the
 * connection through the same bookkeeping as every other close: the client
 * leaves the transport's table and the layer above is told. TCP used to only
 * uv_close() the handle, so the RPC server's ledger kept the client forever
 * (max_clients permanently consumed) and the transport's client table kept a
 * pointer to a block on_client_close was about to free. IPC used to discard
 * the buffered bytes and keep the connection: a stream cannot resynchronize
 * after a partial frame is dropped, so the connection was wedged for good --
 * still counted, still "connected", every later frame misparsed.
 *
 * Reachable without an attacker: a handler that runs the loop (a blocking
 * await does) stops frame processing for its connection, so the peer's
 * in-flight bytes pile up in the read buffer while the handler runs.
 *
 * Runs on both stream transports. A sibling driver is exactly where this
 * defect shape recurs, so the scenario is table-driven instead of TCP-only.
 *
 * Run: ctest -R read_buffer_overflow
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <uv.h>

#include "uvrpc.h"
#include "free_port.h"

#define WATCHDOG_MS 30000
#define PARAM_SIZE 60000
#define REQUESTS 6            /* ~360 KB, well past the 256 KB read buffer */
#define HANDLER_TURNS 200

static int failures;
static int handler_calls;
static uv_loop_t* handler_loop;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("      FAIL: %s\n", what);
        failures++;
    }
}

static void watchdog_cb(uv_timer_t* timer) {
    uv_stop(uv_handle_get_loop((uv_handle_t*)timer));
    printf("FAIL: run exceeded %d ms\n", WATCHDOG_MS);
    failures++;
    _exit(1);
}

static void noop_response(uvrpc_response_t* resp, void* ctx) {
    (void)resp;
    (void)ctx;
}

/* Deliberately runs the loop from inside the handler: that is what keeps
 * process_frames from draining this connection, so more bytes arrive. */
static void flood_handler(uvrpc_request_t* req, void* ctx) {
    (void)req;
    (void)ctx;
    handler_calls++;
    for (int i = 0; i < HANDLER_TURNS; i++) {
        uv_run(handler_loop, UV_RUN_NOWAIT);
    }
}

/* One full server+client run over the given address. Owns its loop so one
 * scenario cannot leave handles behind for the next. Returns 1 when it ran,
 * 0 when the server could not bind -- the port may have been taken between
 * the probe and the bind, and the caller retries (see free_port.h). */
static int run_scenario(const char* label, const char* address) {
    uv_loop_t loop;
    uv_timer_t watchdog;

    printf("-- %s (%s)\n", label, address);
    handler_calls = 0;

    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        failures++;
        return 0;
    }
    handler_loop = &loop;

    uv_timer_init(&loop, &watchdog);
    uv_timer_start(&watchdog, watchdog_cb, WATCHDOG_MS, 0);
    uv_unref((uv_handle_t*)&watchdog);

    uvrpc_config_t* cfg = uvrpc_config_new();
    if (!cfg) {
        printf("FAIL: uvrpc_config_new\n");
        failures++;
        uv_close((uv_handle_t*)&watchdog, NULL);
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_loop_close(&loop);
        return 0;
    }
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, address);
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        uv_close((uv_handle_t*)&watchdog, NULL);
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_loop_close(&loop);
        return 0;
    }

    check(uvrpc_server_register(server, "flood", flood_handler, NULL) == UVRPC_OK,
          "handler registered");
    if (uvrpc_server_start(server) != UVRPC_OK) {
        /* Not a failure: the probed port may have been taken in between. */
        uvrpc_client_free(client);
        uvrpc_server_free(server);
        uv_close((uv_handle_t*)&watchdog, NULL);
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_loop_close(&loop);
        return 0;
    }
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 50; i++) uv_run(&loop, UV_RUN_NOWAIT);

    uint8_t params[PARAM_SIZE];
    memset(params, 0x5a, sizeof(params));
    for (int i = 0; i < REQUESTS; i++) {
        check(uvrpc_client_call_oneway(client, "flood", params, sizeof(params)) == UVRPC_OK,
              "oneway request accepted");
    }

    for (int i = 0; i < 2000 && handler_calls < REQUESTS; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    check(handler_calls > 0, "the handler ran");

    /* The overflowed connection was closed; the client must be off the ledger
     * just like any other closed connection. */
    check(uvrpc_server_get_client_count(server) == 0,
          "the overflowed client is not left on the server ledger");

    /* The server closed the connection; the client must learn it, or it keeps
     * accepting calls that can never be answered and the caller waits out a
     * deadline it was never going to beat. */
    for (int i = 0; i < 2000; i++) uv_run(&loop, UV_RUN_NOWAIT);
    check(uvrpc_client_call(client, "flood", params, sizeof(params),
                            noop_response, NULL) == UVRPC_ERROR_NOT_CONNECTED,
          "the client was told the connection died");

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 100; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }

    uv_close((uv_handle_t*)&watchdog, NULL);
    for (int i = 0; i < 100 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    if (uv_loop_close(&loop) != 0) {
        printf("FAIL: uv_loop_close did not return 0 -- a handle was never closed\n");
        failures++;
    }
    return 1;
}

static int try_tcp_port(int port) {
    char address[64];
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);
    return run_scenario("tcp", address);
}

int main(void) {
    char ipc_address[64];

    setvbuf(stdout, NULL, _IONBF, 0);

    snprintf(ipc_address, sizeof(ipc_address), "ipc:///tmp/uvrpc_overflow_%d.sock",
             (int)getpid());
    unlink(ipc_address + strlen("ipc://"));

    check(acceptance_free_port_retry(try_tcp_port) > 0,
          "the TCP scenario got a port it could bind");
    run_scenario("ipc", ipc_address);
    unlink(ipc_address + strlen("ipc://"));

    if (failures) {
        printf("\nread_buffer_overflow: %d failure(s)\n", failures);
        return 1;
    }
    printf("\nread_buffer_overflow: OK\n");
    return 0;
}
