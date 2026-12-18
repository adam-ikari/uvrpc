/*
 * A host that is not an IPv4 literal must be refused, not reinterpreted.
 *
 * parse_tcp_address() / parse_udp_address() only split host:port -- nothing in
 * either transport resolves a name. The host then went straight into
 * uv_ip4_addr(), whose return value was discarded. libuv zeroes the sockaddr
 * before failing, so the address that reached bind/connect was 0.0.0.0:port:
 *
 *   - listen: the wildcard bind SUCCEEDS, so a server configured with a typo'd
 *     host listened on every interface and uvbus_listen() returned OK -- the
 *     caller believed it was bound to one host when it was bound to all.
 *   - connect: the client silently talked to loopback instead of the host it
 *     was given.
 *
 * The fix validates the host in all four entry points (TCP/UDP x listen/
 * connect) and returns UVBUS_ERROR_INVALID_PARAM. This test pins the refusal
 * for each of them, and that the object can still be freed and the loop closed
 * afterwards (the refusal must not leave a handle or a reference behind).
 *
 * Run: ctest -R address_validation
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <uv.h>

#include "uvrpc.h"
#include "../free_port.h"

#define WATCHDOG_MS 30000
#define TURNS 50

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

static void turn(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
}

/* A server whose address cannot be understood must fail to start with the
 * specific "your argument is wrong" code, not the generic transport one. */
static void expect_listen_refused(uv_loop_t* loop, uvbus_loop_registry_t* registry,
                                  uvbus_transport_type_t transport,
                                  const char* address, const char* label) {
    printf("  %-10s ", label);

    uvrpc_config_t* cfg = uvrpc_config_new();
    cfg = uvrpc_config_set_loop_registry(cfg, registry);
    cfg = uvrpc_config_set_loop(cfg, loop);
    cfg = uvrpc_config_set_address(cfg, address);
    cfg = uvrpc_config_set_transport(cfg, transport);

    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL, "uvrpc_server_create returned NULL");
    if (!server) {
        return;
    }

    int rc = uvrpc_server_start(server);
    printf("start rc=%d\n", rc);
    check(rc == UVRPC_ERROR_INVALID_PARAM,
          "an unparseable host was not refused with INVALID_PARAM");

    uvrpc_server_free(server);
    turn(loop, TURNS);
}

/* Same for a client: the connect must be refused synchronously, and freeing
 * the client afterwards has to leave the loop closable (the connect hold is
 * returned on the refusal path). */
static void expect_connect_refused(uv_loop_t* loop, uvbus_loop_registry_t* registry,
                                    uvbus_transport_type_t transport,
                                    const char* address, const char* label) {
    printf("  %-10s ", label);

    uvrpc_config_t* cfg = uvrpc_config_new();
    cfg = uvrpc_config_set_loop_registry(cfg, registry);
    cfg = uvrpc_config_set_loop(cfg, loop);
    cfg = uvrpc_config_set_address(cfg, address);
    cfg = uvrpc_config_set_transport(cfg, transport);

    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(client != NULL, "uvrpc_client_create returned NULL");
    if (!client) {
        return;
    }

    int rc = uvrpc_client_connect(client);
    printf("connect rc=%d\n", rc);
    check(rc == UVRPC_ERROR_INVALID_PARAM,
          "connecting to an unparseable host did not report INVALID_PARAM");

    uvrpc_client_free(client);
    turn(loop, TURNS);
}

int main(void) {
    uv_loop_t loop;
    uv_timer_t watchdog;
    uvbus_loop_registry_t* registry;
    char tcp_addr[64];
    char udp_addr[64];
    int port;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        return 1;
    }

    uv_timer_init(&loop, &watchdog);
    uv_timer_start(&watchdog, watchdog_cb, WATCHDOG_MS, 0);
    uv_unref((uv_handle_t*)&watchdog);

    registry = uvbus_loop_registry_new();
    check(registry != NULL, "loop registry created");
    if (!registry) {
        return 1;
    }

    port = acceptance_free_port();
    snprintf(tcp_addr, sizeof(tcp_addr), "tcp://not.an.ip:%d", port);
    snprintf(udp_addr, sizeof(udp_addr), "udp://not.an.ip:%d", port);

    printf("refusing addresses that are not IPv4 literals\n");
    expect_listen_refused(&loop, registry, UVBUS_TRANSPORT_TCP, tcp_addr, "TCP listen");
    expect_listen_refused(&loop, registry, UVBUS_TRANSPORT_UDP, udp_addr, "UDP listen");
    expect_connect_refused(&loop, registry, UVBUS_TRANSPORT_TCP, tcp_addr, "TCP connect");
    expect_connect_refused(&loop, registry, UVBUS_TRANSPORT_UDP, udp_addr, "UDP connect");

    /* The port half of the same address: atoi() turned "abc" into 0 and let
     * htons() truncate 70000 to 4464, so both bound a random port and said OK. */
    printf("refusing ports that are not a number in 1..65535\n");
    expect_listen_refused(&loop, registry, UVBUS_TRANSPORT_TCP,
                          "tcp://127.0.0.1:notaport", "TCP port");
    expect_listen_refused(&loop, registry, UVBUS_TRANSPORT_UDP,
                          "udp://127.0.0.1:notaport", "UDP port");
    expect_listen_refused(&loop, registry, UVBUS_TRANSPORT_TCP,
                          "tcp://127.0.0.1:70000", "TCP range");
    expect_listen_refused(&loop, registry, UVBUS_TRANSPORT_UDP,
                          "udp://127.0.0.1:70000", "UDP range");
    expect_listen_refused(&loop, registry, UVBUS_TRANSPORT_TCP,
                          "tcp://127.0.0.1:0", "TCP zero");
    expect_connect_refused(&loop, registry, UVBUS_TRANSPORT_TCP,
                           "tcp://127.0.0.1:notaport", "TCP c-port");
    expect_connect_refused(&loop, registry, UVBUS_TRANSPORT_UDP,
                           "udp://127.0.0.1:notaport", "UDP c-port");

    uvbus_loop_registry_free(registry);
    uv_close((uv_handle_t*)&watchdog, NULL);

    for (int i = 0; i < 200 && uv_loop_alive(&loop); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }

    check(uv_loop_close(&loop) == 0,
          "uv_loop_close did not return 0 -- a handle was never closed");

    if (failures) {
        printf("\naddress_validation: %d failure(s)\n", failures);
        return 1;
    }
    printf("\naddress_validation: OK\n");
    return 0;
}
