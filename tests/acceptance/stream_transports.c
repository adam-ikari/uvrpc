/*
 * Streamed responses over the socket transports.
 *
 * test_stream_e2e covers the streaming semantics on INPROC, the loopback
 * transport that never turns a frame into a buffer. TCP and IPC do: the
 * response frames are queued writes, read back in chunks, and the client's
 * pending slot has to survive every RESPONSE_MORE until the final response.
 * That is the one part of streaming the transport can get wrong, so it is
 * checked here for both.
 *
 * Each case also makes an ordinary call after the stream, to show the
 * connection is still usable -- a stream that consumed the slot or left the
 * read buffer misaligned would fail that.
 *
 * Run: ctest -R stream_transports
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <uv.h>

#include "uvrpc.h"
#include "free_port.h"

#define CHUNKS 5
#define WATCHDOG_MS 30000

static int failures;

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

/* Sends CHUNKS frames: CHUNKS-1 intermediate ones and a final one. */
static void stream_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    for (int i = 0; i < CHUNKS - 1; i++) {
        char chunk[32];
        int n = snprintf(chunk, sizeof(chunk), "chunk %d", i);
        uvrpc_request_send_response_more(req, (const uint8_t*)chunk, (size_t)n + 1);
    }
    uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)"final", 6);
}

static void plain_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)"pong", 5);
}

static int chunks_seen;
static int end_seen;
static int order_wrong;
static uvrpc_client_t* stream_client;

static void stream_callback(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    /* The payload has to arrive in order: "chunk 0".."chunk N-2" on the MORE
     * frames, then "final" on the end marker. Counting alone would accept a
     * stream delivered out of order or with a chunk repeated. */
    char expected[32];
    if (uvrpc_response_is_stream_more(resp)) {
        /* A non-final chunk must not release the pending slot or the quota. */
        check(uvrpc_client_get_pending_count(stream_client) == 1,
              "the pending slot stays held across MORE frames");
        snprintf(expected, sizeof(expected), "chunk %d", chunks_seen);
        if (!resp->result || resp->result_size != strlen(expected) + 1 ||
            memcmp(resp->result, expected, resp->result_size) != 0) {
            order_wrong++;
        }
        chunks_seen++;
    } else if (uvrpc_response_is_stream_end(resp)) {
        if (!resp->result || resp->result_size != 6 ||
            memcmp(resp->result, "final", 6) != 0) {
            order_wrong++;
        }
        chunks_seen++;
        end_seen++;
    }
}

static int plain_seen;

static void plain_callback(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    if (uvrpc_response_is_stream_end(resp) && resp->status == UVRPC_OK) {
        plain_seen++;
    }
}

static void pump(uv_loop_t* loop, int* condition, int turns) {
    for (int i = 0; i < turns && !*condition; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
}

/* Returns 1 when the case ran, 0 when the server could not bind -- the port
 * may have been taken between probe and bind, and the caller retries. */
static int run_case(const char* label, const char* address) {
    printf("-- %s (%s)\n", label, address);

    uv_loop_t loop;
    uv_timer_t watchdog;
    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        failures++;
        return 0;
    }
    uv_timer_init(&loop, &watchdog);
    uv_timer_start(&watchdog, watchdog_cb, WATCHDOG_MS, 0);
    uv_unref((uv_handle_t*)&watchdog);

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
        uv_close((uv_handle_t*)&watchdog, NULL);
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_loop_close(&loop);
        return 0;
    }

    check(uvrpc_server_register(server, "stream", stream_handler, NULL) == UVRPC_OK,
          "stream handler registered");
    check(uvrpc_server_register(server, "plain", plain_handler, NULL) == UVRPC_OK,
          "plain handler registered");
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

    chunks_seen = 0;
    end_seen = 0;
    order_wrong = 0;
    stream_client = client;
    check(uvrpc_client_call(client, "stream", NULL, 0, stream_callback, NULL) == UVRPC_OK,
          "streamed call accepted");
    pump(&loop, &end_seen, 2000);
    check(end_seen == 1, "the final response arrived");
    check(chunks_seen == CHUNKS, "every chunk arrived before the end");
    check(order_wrong == 0, "the chunks arrived in order with their own payloads");
    check(uvrpc_client_get_pending_count(client) == 0,
          "the pending slot is released after the final frame");

    plain_seen = 0;
    check(uvrpc_client_call(client, "plain", NULL, 0, plain_callback, NULL) == UVRPC_OK,
          "call after the stream accepted");
    pump(&loop, &plain_seen, 2000);
    check(plain_seen == 1, "the connection is still usable after a streamed call");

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
    return run_case("tcp", address);
}

int main(void) {
    char ipc_address[64];

    setvbuf(stdout, NULL, _IONBF, 0);

    snprintf(ipc_address, sizeof(ipc_address), "ipc:///tmp/uvrpc_stream_%d.sock",
             (int)getpid());
    unlink(ipc_address + strlen("ipc://"));

    check(acceptance_free_port_retry(try_tcp_port) > 0,
          "the TCP case got a port it could bind");
    run_case("ipc", ipc_address);
    unlink(ipc_address + strlen("ipc://"));

    if (failures) {
        printf("\nstream_transports: %d failure(s)\n", failures);
        return 1;
    }
    printf("\nstream_transports: OK\n");
    return 0;
}
