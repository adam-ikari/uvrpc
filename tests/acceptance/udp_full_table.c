/*
 * A UDP peer that found the transport table full has no identity to hand up.
 *
 * The UDP transport keys a peer by the address of its slot in client_addrs[].
 * When the table is full there is no slot, and it passes NULL upward ("Table
 * full: this peer has no slot, so there is nothing stable to hand out",
 * src/uvbus_transport_udp.c). uvrpc_server's receive callback treats that
 * pointer as an identity: it scans client_ctxs[] for it and inserts it when it
 * is absent. NULL is then stored as if it were a client.
 *
 * Two harms follow, and the second is why this is a gate rather than a
 * curiosity:
 *
 *   1. NULL can never be removed. server_conn_closed() ignores a NULL
 *      client_ctx, and no peer could report it: the transport reports the
 *      address of a real slot, and NULL is not one.
 *   2. max_clients is enforced against exactly this ledger, so the permanent
 *      NULL entry is a permanently consumed client slot. Even after every
 *      transport slot has expired, max_clients = 2 serves only one real
 *      client.
 *
 * The peer table is a hardcoded 1024 entries (src/uvbus_transport_udp.c), so
 * filling it takes 1024 plain UDP sockets -- each source port is one peer.
 * Registration datagrams are enough: a slot is created before the magic is
 * looked at, and they never reach the RPC layer.
 *
 * What this pins: after a slotless peer's request, the client count stays 0;
 * once the transport slots expire, two real clients are both served.
 *
 * Run: ctest -R udp_full_table
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <uv.h>

#include "uvrpc.h"
#include "../free_port.h"

#define PUMP_TURNS 400
/* src/uvbus_transport_udp.c: "server->max_clients = 1024". */
#define FILLER_COUNT 1024
/* Each peer's registration is sent this many times, spread over rounds: one
 * dropped datagram must not leave the table one entry short. */
#define FILLER_ROUNDS 3
/* Datagrams handed to the loop between turns, so the socket receive buffer
 * never holds the whole burst at once. */
#define SEND_CHUNK 32
#define IDLE_MS 1000u
#define IDLE_WAIT_MS 2500u
#define CALL_TIMEOUT_MS 500u

static int failures;
static int replies;
static int last_error_code;
static int call_timeout;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("      FAIL: %s\n", what);
        failures++;
    }
}

static void stop_loop_cb(uv_timer_t* timer) {
    uv_stop(uv_handle_get_loop((uv_handle_t*)timer));
}

static void call_timeout_cb(uv_timer_t* timer) {
    call_timeout = 1;
    uv_stop(uv_handle_get_loop((uv_handle_t*)timer));
}

static void handler(uvrpc_request_t* req, void* ctx) {
    static const uint8_t pong[] = {'p', 'o', 'n', 'g'};
    (void)ctx;
    uvrpc_request_send_response(req, UVRPC_OK, pong, sizeof(pong));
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

static uvrpc_client_t* connect_client(uv_loop_t* loop,
                                      uvbus_loop_registry_t* registry,
                                      const char* address) {
    uvrpc_config_t* cfg = uvrpc_config_set_loop_registry(uvrpc_config_new(), registry);
    cfg = uvrpc_config_set_loop(cfg, loop);
    cfg = uvrpc_config_set_address(cfg, address);
    cfg = uvrpc_config_set_transport(cfg, UVBUS_TRANSPORT_UDP);

    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    if (!client) {
        return NULL;
    }
    if (uvrpc_client_connect(client) != UVRPC_OK) {
        uvrpc_client_free(client);
        return NULL;
    }
    for (int i = 0; i < PUMP_TURNS; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
    return client;
}

/* Returns non-zero when the call completed with UVRPC_OK. */
static int call_once(uvrpc_client_t* client, uv_loop_t* loop, uv_timer_t* timer) {
    replies = 0;
    last_error_code = -1;
    call_timeout = 0;
    if (uvrpc_client_call(client, "ping", (const uint8_t*)"p", 1,
                          on_response, NULL) != UVRPC_OK) {
        return 0;
    }
    uv_timer_start(timer, call_timeout_cb, CALL_TIMEOUT_MS, 0);
    while (replies == 0 && !call_timeout) {
        uv_run(loop, UV_RUN_ONCE);
    }
    uv_timer_stop(timer);
    return replies > 0 && last_error_code == UVRPC_OK;
}

static void wait_ms(uv_loop_t* loop, uv_timer_t* timer, uint64_t ms) {
    uv_timer_start(timer, stop_loop_cb, ms, 0);
    uv_run(loop, UV_RUN_DEFAULT);
    uv_timer_stop(timer);
}

int main(void) {
    uv_loop_t loop;
    uv_timer_t timer;
    uvbus_loop_registry_t* registry;
    char address[64];
    char idle_value[16];
    struct sockaddr_in server_addr;
    uvrpc_config_t* cfg;
    uvrpc_server_t* server;
    uvrpc_client_t* slotless;
    uvrpc_client_t* first;
    uvrpc_client_t* second;
    int fillers[FILLER_COUNT];
    int filler_open = 0;
    int port;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        return 1;
    }
    uv_timer_init(&loop, &timer);

    snprintf(idle_value, sizeof(idle_value), "%u", IDLE_MS);
    setenv("UVRPC_UDP_PEER_IDLE_MS", idle_value, 1);

    registry = uvbus_loop_registry_new();
    check(registry != NULL, "loop registry created");
    if (!registry) {
        return 1;
    }

    printf("a UDP peer with no transport slot is not a client\n");

    port = acceptance_free_port();
    snprintf(address, sizeof(address), "udp://127.0.0.1:%d", port);

    cfg = uvrpc_config_set_loop_registry(uvrpc_config_new(), registry);
    cfg = uvrpc_config_set_loop(cfg, &loop);
    cfg = uvrpc_config_set_address(cfg, address);
    cfg = uvrpc_config_set_transport(cfg, UVBUS_TRANSPORT_UDP);
    cfg = uvrpc_config_set_max_clients(cfg, 2);

    server = uvrpc_server_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL, "server created");
    if (!server) {
        return 1;
    }
    uvrpc_server_register(server, "ping", handler, NULL);
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");

    /* Fill every transport slot with peers that never talk RPC. */
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    server_addr.sin_port = htons((uint16_t)port);
    static const char reg[] = "UVRPC_REG";

    for (int i = 0; i < FILLER_COUNT; i++) {
        fillers[i] = socket(AF_INET, SOCK_DGRAM, 0);
        if (fillers[i] < 0) {
            break;
        }
        filler_open++;
    }
    check(filler_open == FILLER_COUNT, "one UDP socket per transport slot");

    for (int round = 0; round < FILLER_ROUNDS; round++) {
        for (int i = 0; i < filler_open; i++) {
            sendto(fillers[i], reg, sizeof(reg) - 1, 0,
                   (struct sockaddr*)&server_addr, sizeof(server_addr));
            if ((i + 1) % SEND_CHUNK == 0) {
                for (int turn = 0; turn < 4; turn++) {
                    uv_run(&loop, UV_RUN_NOWAIT);
                }
            }
        }
        for (int turn = 0; turn < 20; turn++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
    }

    /* A real client whose datagrams find the table full. Its request is
     * accepted by the RPC layer today, with NULL as its identity. */
    slotless = connect_client(&loop, registry, address);
    check(slotless != NULL, "third peer connected");
    if (slotless) {
        (void)call_once(slotless, &loop, &timer);
    }
    check(uvrpc_server_get_client_count(server) == 0,
          "a peer with no transport slot is not counted as a client");

    /* Let every transport slot expire. */
    wait_ms(&loop, &timer, IDLE_WAIT_MS);

    /* With max_clients = 2, both real clients fit -- unless the NULL entry is
     * still holding one of the two slots. */
    first = connect_client(&loop, registry, address);
    check(first != NULL, "first real client connected");
    check(first && call_once(first, &loop, &timer), "first real client was answered");

    second = connect_client(&loop, registry, address);
    check(second != NULL, "second real client connected");
    check(second && call_once(second, &loop, &timer), "second real client was answered");

    if (second) {
        uvrpc_client_free(second);
    }
    if (first) {
        uvrpc_client_free(first);
    }
    if (slotless) {
        uvrpc_client_free(slotless);
    }
    for (int i = 0; i < filler_open; i++) {
        close(fillers[i]);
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

    unsetenv("UVRPC_UDP_PEER_IDLE_MS");

    if (failures) {
        printf("\nudp_full_table: %d failure(s)\n", failures);
        return 1;
    }
    printf("\nudp_full_table: OK\n");
    return 0;
}
