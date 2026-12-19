/*
 * A broadcast callback runs inline on the two in-process transports. If it
 * disconnects a client -- itself or another one -- the delivery loop must
 * still reach every client that was connected when the broadcast started,
 * and must never touch a block that the disconnect freed.
 *
 * SAMELOOP walked the server's live array. A disconnect swaps the last client
 * into the removed slot and shrinks the count, so a client the loop had not
 * visited yet could move behind the cursor and miss the message. INPROC took a
 * snapshot of the array, but the snapshot kept raw pointers: disconnecting a
 * client from an earlier callback freed the block, and the next iteration read
 * it.
 *
 * Both cases are deterministic on SAMELOOP. The "another client" case on
 * INPROC is a use-after-free that only a sanitizer build reports.
 *
 * Run: ctest -R broadcast_callback_disconnect
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <uv.h>

#include "uvbus.h"
#include "uvbus_config.h"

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

typedef struct {
    uvbus_t** victim;  /* slot to disconnect during this callback, or NULL */
    int received;
} recv_ctx_t;

static void recv_maybe_disconnect(const uint8_t* data, size_t size,
                                 void* client_ctx, void* server_ctx) {
    (void)data;
    (void)size;
    (void)server_ctx;
    recv_ctx_t* ctx = (recv_ctx_t*)client_ctx;
    ctx->received++;
    if (ctx->victim && *ctx->victim) {
        /* Clear the slot first: the block is gone once uvbus_free returns,
         * and a nested delivery must not free it twice. */
        uvbus_t* bus = *ctx->victim;
        *ctx->victim = NULL;
        uvbus_free(bus);
    }
}

/* victim_index: 1 = the callback frees its own client, 2 = it frees the other
 * client. buses[0] is the server. */
static void run_case(uv_loop_t* loop,
                     uvbus_loop_registry_t* registry,
                     uvbus_transport_type_t type,
                     const char* label,
                     const char* address,
                     int victim_index) {
    static const uint8_t msg[] = {'h', 'i'};
    uvbus_t* buses[3] = {NULL, NULL, NULL};
    recv_ctx_t ctx_a = {0};
    recv_ctx_t ctx_b = {0};

    printf("  %-8s callback frees %s\n", label,
           victim_index == 1 ? "itself" : "the other client");

    uvbus_config_t* cfg = uvbus_config_new();
    uvbus_config_set_loop(cfg, loop);
    uvbus_config_set_loop_registry(cfg, registry);
    uvbus_config_set_transport(cfg, type);
    uvbus_config_set_address(cfg, address);
    buses[0] = uvbus_server_new(cfg);
    uvbus_config_free(cfg);
    check(buses[0] != NULL, "server bus created");
    if (!buses[0]) {
        return;
    }
    check(uvbus_listen(buses[0]) == UVBUS_OK, "server is listening");

    for (int i = 1; i <= 2; i++) {
        cfg = uvbus_config_new();
        uvbus_config_set_loop(cfg, loop);
        uvbus_config_set_loop_registry(cfg, registry);
        uvbus_config_set_transport(cfg, type);
        uvbus_config_set_address(cfg, address);
        uvbus_config_set_recv_callback(cfg,
                                       recv_maybe_disconnect,
                                       i == 1 ? (void*)&ctx_a : (void*)&ctx_b);
        buses[i] = uvbus_client_new(cfg);
        uvbus_config_free(cfg);
        check(buses[i] != NULL, "client bus created");
        if (!buses[i]) {
            return;
        }
        check(uvbus_connect(buses[i]) == UVBUS_OK, "client connected");
    }

    ctx_a.victim = &buses[victim_index];

    check(uvbus_broadcast(buses[0], msg, sizeof(msg)) == UVBUS_OK,
          "broadcast accepted");
    check(ctx_a.received == 1, "the callback that disconnects ran once");
    check(ctx_b.received == (victim_index == 2 ? 0 : 1),
          victim_index == 2
              ? "a client disconnected mid-broadcast is not delivered to"
              : "the other client still gets the message");

    for (int i = 0; i < 3; i++) {
        if (buses[i]) {
            uvbus_free(buses[i]);
        }
    }
}

int main(void) {
    uv_loop_t loop;
    uv_timer_t watchdog;
    uvbus_loop_registry_t* registry;
    char inproc_address[64];
    char sameloop_address[64];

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

    printf("a broadcast callback may disconnect a client\n");

    snprintf(inproc_address, sizeof(inproc_address), "inproc://uvrpc_bdisc_%d",
             (int)getpid());
    snprintf(sameloop_address, sizeof(sameloop_address), "sameloop://uvrpc_bdisc_%d",
             (int)getpid());

    run_case(&loop, registry, UVBUS_TRANSPORT_INPROC, "INPROC", inproc_address, 1);
    run_case(&loop, registry, UVBUS_TRANSPORT_INPROC, "INPROC", inproc_address, 2);
    run_case(&loop, registry, UVBUS_TRANSPORT_SAMELOOP, "SAMELOOP", sameloop_address, 1);
    run_case(&loop, registry, UVBUS_TRANSPORT_SAMELOOP, "SAMELOOP", sameloop_address, 2);

    uvbus_loop_registry_free(registry);
    uv_close((uv_handle_t*)&watchdog, NULL);

    for (int i = 0; i < 200 && uv_loop_alive(&loop); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }

    if (uv_loop_close(&loop) != 0) {
        printf("FAIL: uv_loop_close did not return 0 -- a handle was never closed\n");
        failures++;
    }

    if (failures) {
        printf("\nbroadcast_callback_disconnect: %d failure(s)\n", failures);
        return 1;
    }
    printf("\nbroadcast_callback_disconnect: OK\n");
    return 0;
}
