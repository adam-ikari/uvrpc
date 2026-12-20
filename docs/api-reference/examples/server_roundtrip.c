/* The server side of one round trip: create, register, start, serve, report.
 * INPROC keeps it self-contained (no port to pick), so it also shows the
 * registry the in-process transports need. */
#include <stdio.h>
#include <string.h>

#include <uv.h>

#include "uvrpc.h"

static int responses;

static void echo_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    printf("[server] method=%s params=%zu bytes\n", req->method, req->params_size);
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
}

static void on_response(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    printf("[client] status=%d result=%zu bytes\n", resp->status, resp->result_size);
    responses++;
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://api-server");

    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_server_register(server, "echo", echo_handler, NULL);
    printf("[main] server started: %d\n", uvrpc_server_start(server));

    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    uvrpc_client_connect(client);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    const char* text = "hello";
    uvrpc_client_call(client, "echo", (const uint8_t*)text, strlen(text) + 1,
                      on_response, NULL);
    for (int i = 0; i < 50 && responses == 0; i++) uv_run(&loop, UV_RUN_NOWAIT);

    printf("[main] clients=%d requests=%llu responses=%llu\n",
           uvrpc_server_get_client_count(server),
           (unsigned long long)uvrpc_server_get_total_requests(server),
           (unsigned long long)uvrpc_server_get_total_responses(server));

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    uvbus_loop_registry_free(registry);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    printf("[main] loop close=%d\n", uv_loop_close(&loop));
    return 0;
}
