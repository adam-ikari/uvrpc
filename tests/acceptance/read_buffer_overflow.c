/*
 * A TCP read that would overrun the 256 KB frame buffer closes the connection.
 * That close has to go through the same bookkeeping as every other close: the
 * client leaves the transport's table and the layer above is told. It used to
 * only uv_close() the handle, so the RPC server's ledger kept the client
 * forever (max_clients permanently consumed) and the transport's client table
 * kept a pointer to a block on_client_close was about to free.
 *
 * Reachable without an attacker: a handler that runs the loop (a blocking
 * await does) stops frame processing for its connection, so the peer's
 * in-flight bytes pile up in the read buffer while the handler runs.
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

int main(void) {
    uv_loop_t loop;
    uv_timer_t watchdog;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        return 1;
    }
    handler_loop = &loop;

    uv_timer_init(&loop, &watchdog);
    uv_timer_start(&watchdog, watchdog_cb, WATCHDOG_MS, 0);
    uv_unref((uv_handle_t*)&watchdog);

    int port = acceptance_free_port();
    check(port > 0, "a free port");
    char address[64];
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, address);
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        uv_loop_close(&loop);
        return 1;
    }

    check(uvrpc_server_register(server, "flood", flood_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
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
          "the closed client is not left on the server ledger");

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 100; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }

    uv_close((uv_handle_t*)&watchdog, NULL);
    for (int i = 0; i < 100 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    if (uv_loop_close(&loop) != 0) {
        printf("FAIL: uv_loop_close did not return 0 -- a handle was never closed\n");
        failures++;
    }

    if (failures) {
        printf("\nread_buffer_overflow: %d failure(s)\n", failures);
        return 1;
    }
    printf("\nread_buffer_overflow: OK\n");
    return 0;
}
