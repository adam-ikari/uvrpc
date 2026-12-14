/*
 * Scale-out unit check: several fully independent uvrpc instances in one
 * process, each on its own uv_loop_t in its own thread.
 *
 * The library creates no threads and shares no mutable state, so scaling to
 * more cores is the application's job: run N instances, each pinned to a loop.
 * This test verifies that unit really is independent -- each thread does a
 * complete INPROC server/client round trip on its own loop and its own
 * registry, and any cross-instance sharing would show up as a wrong count,
 * a crash, or (under ThreadSanitizer) a data race.
 *
 * It does not test any "automatic" scaling: there is no such configuration.
 */
#include <stdio.h>
#include <string.h>
#include <uv.h>

#include "uvrpc.h"

#define THREADS 4
#define ROUNDS 50

typedef struct {
    int index;
    int failures;
    int replies;  /* per instance: a shared counter would race between threads */
} worker_t;

static void echo_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
    uvrpc_request_free(req);
}

static void on_reply(uvrpc_response_t* resp, void* ctx) {
    worker_t* w = (worker_t*)ctx;
    if (resp->status == UVRPC_OK) w->replies++;
}

static void worker(void* arg) {
    worker_t* w = (worker_t*)arg;
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    char address[64];
    snprintf(address, sizeof(address), "inproc://multiloop-%d", w->index);

    uvrpc_config_t* scfg = uvrpc_config_new();
    uvrpc_config_set_loop(scfg, &loop);
    uvrpc_config_set_loop_registry(scfg, registry);
    uvrpc_config_set_address(scfg, address);
    uvrpc_config_set_transport(scfg, UVBUS_TRANSPORT_INPROC);
    uvrpc_server_t* server = uvrpc_server_create(scfg);
    uvrpc_config_free(scfg);
    if (!server || uvrpc_server_register(server, "echo", echo_handler, NULL) != UVRPC_OK ||
        uvrpc_server_start(server) != UVRPC_OK) {
        w->failures++;
        if (server) uvrpc_server_free(server);
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }

    uvrpc_config_t* ccfg = uvrpc_config_new();
    uvrpc_config_set_loop(ccfg, &loop);
    uvrpc_config_set_loop_registry(ccfg, registry);
    uvrpc_config_set_address(ccfg, address);
    uvrpc_config_set_transport(ccfg, UVBUS_TRANSPORT_INPROC);
    uvrpc_client_t* client = uvrpc_client_create(ccfg);
    uvrpc_config_free(ccfg);
    if (!client) {
        w->failures++;
        uvrpc_server_free(server);
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }
    uvrpc_client_connect(client);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    int sent = 0;
    for (int round = 0; round < ROUNDS; round++) {
        int32_t value = w->index * 1000 + round;
        w->replies = 0;
        if (uvrpc_client_call(client, "echo", (const uint8_t*)&value,
                              sizeof(value), on_reply, w) != UVRPC_OK) {
            w->failures++;
            continue;
        }
        sent++;
        for (int i = 0; i < 200 && w->replies == 0; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
        if (w->replies != 1) w->failures++;
    }
    if (sent != ROUNDS) w->failures++;

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    for (int i = 0; i < 40; i++) {
        if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break;
    }
    uvbus_loop_registry_free(registry);
    uv_loop_close(&loop);
}

int main(void) {
    uv_thread_t threads[THREADS];
    worker_t workers[THREADS];

    for (int i = 0; i < THREADS; i++) {
        workers[i].index = i;
        workers[i].failures = 0;
        workers[i].replies = 0;
        if (uv_thread_create(&threads[i], worker, &workers[i]) != 0) {
            printf("FAIL: could not start thread %d\n", i);
            return 1;
        }
    }

    int failures = 0;
    for (int i = 0; i < THREADS; i++) {
        uv_thread_join(&threads[i]);
        if (workers[i].failures) {
            printf("FAIL: instance %d had %d failure(s)\n", i, workers[i].failures);
        }
        failures += workers[i].failures;
    }

    if (failures == 0) {
        printf("multiloop threads: %d instances x %d rounds: OK\n", THREADS, ROUNDS);
        return 0;
    }
    printf("multiloop threads: %d failure(s)\n", failures);
    return 1;
}
