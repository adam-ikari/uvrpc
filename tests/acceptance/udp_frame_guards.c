/*
 * A malformed UDP datagram must be dropped, not dispatched and not counted.
 *
 * The UDP server's receive path records the peer BEFORE it looks at the
 * payload: the slot is taken, the RPC layer is told a client exists, and only
 * then are the length prefix and the frame checked. protocol_robustness.c
 * covers the same class of input over TCP, where the connection itself is the
 * unit -- a bad frame kills the connection and the peer disappears with it.
 * UDP has no connection to kill: the peer slot is all there is, so the guards
 * have to reject the datagram without leaving anything behind.
 *
 * Every datagram below is sent from a fresh socket (so a fresh source port)
 * with a bad frame, and the assertions are:
 *   - no handler ran (a bad frame must never reach the application);
 *   - the server still answers a genuine call afterwards;
 *   - the client count did not grow by the number of bad datagrams.
 *
 * Run: ctest -R udp_frame_guards
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <uv.h>

#include "uvrpc.h"
#include "../free_port.h"

#define PUMP_TURNS 400
#define PUMP_MS 300
#define CALL_TIMEOUT_MS 2000

static int failures;
static int handler_calls;
static int replies;
static int last_error_code;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("      FAIL: %s\n", what);
        failures++;
    }
}

static void stop_loop_cb(uv_timer_t* timer) {
    uv_stop(uv_handle_get_loop((uv_handle_t*)timer));
}

static void handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    handler_calls++;
    uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)"pong", 4);
    uvrpc_request_free(req);
}

static void on_response(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    if (resp) {
        last_error_code = resp->error_code;
    }
    replies++;
    uvrpc_response_free(resp);
}

static void pump(uv_loop_t* loop, uv_timer_t* timer, uint64_t ms) {
    uv_timer_start(timer, stop_loop_cb, ms, 0);
    uv_run(loop, UV_RUN_DEFAULT);
    uv_timer_stop(timer);
}

/* Send one datagram to the server from a throwaway socket. */
static void send_raw(int port, const uint8_t* data, size_t len) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    (void)sendto(fd, data, len, 0, (struct sockaddr*)&addr, sizeof(addr));
    close(fd);
}

static void put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

int main(void) {
    uv_loop_t loop;
    uv_timer_t timer;
    uvbus_loop_registry_t* registry;
    char address[64];
    int port;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        return 1;
    }
    uv_timer_init(&loop, &timer);

    registry = uvbus_loop_registry_new();
    check(registry != NULL, "loop registry created");
    if (!registry) return 1;

    port = acceptance_free_port();
    snprintf(address, sizeof(address), "udp://127.0.0.1:%d", port);

    uvrpc_config_t* cfg = uvrpc_config_set_loop_registry(uvrpc_config_new(), registry);
    cfg = uvrpc_config_set_loop(cfg, &loop);
    cfg = uvrpc_config_set_address(cfg, address);
    cfg = uvrpc_config_set_transport(cfg, UVBUS_TRANSPORT_UDP);
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL, "server created");
    if (!server) return 1;
    uvrpc_server_register(server, "ping", handler, NULL);
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");

    for (int i = 0; i < PUMP_TURNS; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }

    int count_before = uvrpc_server_get_client_count(server);

    /* 1. shorter than the 4-byte length prefix */
    uint8_t tiny[2] = {0x00, 0x01};
    send_raw(port, tiny, sizeof(tiny));
    pump(&loop, &timer, PUMP_MS);

    /* 2. length prefix of 0 */
    uint8_t zero_len[4];
    put32(zero_len, 0);
    send_raw(port, zero_len, sizeof(zero_len));
    pump(&loop, &timer, PUMP_MS);

    /* 3. length prefix above the 64KB cap */
    uint8_t huge[8];
    put32(huge, 64 * 1024 + 1);
    memset(huge + 4, 'x', 4);
    send_raw(port, huge, sizeof(huge));
    pump(&loop, &timer, PUMP_MS);

    /* 4. prefix promises more than the datagram carries */
    uint8_t short_frame[8];
    put32(short_frame, 100);
    memset(short_frame + 4, 'y', 4);
    send_raw(port, short_frame, sizeof(short_frame));
    pump(&loop, &timer, PUMP_MS);

    check(handler_calls == 0, "no malformed datagram reached the handler");
    check(uvrpc_server_get_client_count(server) == count_before,
          "a malformed datagram does not add a client");

    /* The server must still work: a genuine call after the garbage. */
    uvrpc_config_t* ccfg = uvrpc_config_set_loop_registry(uvrpc_config_new(), registry);
    ccfg = uvrpc_config_set_loop(ccfg, &loop);
    ccfg = uvrpc_config_set_address(ccfg, address);
    ccfg = uvrpc_config_set_transport(ccfg, UVBUS_TRANSPORT_UDP);
    uvrpc_client_t* client = uvrpc_client_create(ccfg);
    uvrpc_config_free(ccfg);
    check(client != NULL, "client created");
    if (client) {
        check(uvrpc_client_connect(client) == UVRPC_OK, "client connected");
        for (int i = 0; i < PUMP_TURNS; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
        replies = 0;
        last_error_code = -1;
        check(uvrpc_client_call(client, "ping", (const uint8_t*)"p", 1,
                                on_response, NULL) == UVRPC_OK,
              "genuine call accepted");
        uv_timer_start(&timer, stop_loop_cb, CALL_TIMEOUT_MS, 0);
        while (replies == 0) {
            uv_run(&loop, UV_RUN_ONCE);
        }
        uv_timer_stop(&timer);
        check(replies > 0 && last_error_code == 0,
              "the genuine call was answered");
        check(handler_calls == 1, "the handler ran exactly once");
        uvrpc_client_free(client);
    }

    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    for (int i = 0; i < PUMP_TURNS; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    uvbus_loop_registry_free(registry);

    uv_close((uv_handle_t*)&timer, NULL);
    for (int i = 0; i < 200 && uv_loop_alive(&loop); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    if (uv_loop_close(&loop) != 0) {
        printf("FAIL: uv_loop_close did not return 0 -- a handle was never closed\n");
        failures++;
    }

    if (failures) {
        printf("\nudp_frame_guards: %d failure(s)\n", failures);
        return 1;
    }
    printf("\nudp_frame_guards: OK\n");
    return 0;
}
