/* The client side: connect, a call, a oneway, and a batch. */
#include <stdio.h>
#include <string.h>

#include <uv.h>

#include "uvrpc.h"

static int answers;

static void echo_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
}

static void note_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    printf("[server] oneway note: %.*s\n", (int)req->params_size, (char*)req->params);
    /* A oneway request has no response frame; none is sent. */
}

static void on_answer(uvrpc_response_t* resp, void* ctx) {
    const char* tag = (const char*)ctx;
    printf("[client] %s: status=%d result=%.*s\n", tag, resp->status,
           (int)resp->result_size, (char*)resp->result);
    answers++;
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://api-client");

    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_server_register(server, "echo", echo_handler, NULL);
    uvrpc_server_register(server, "note", note_handler, NULL);
    uvrpc_server_start(server);

    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    uvrpc_client_set_timeout(client, 1000);
    uvrpc_client_connect(client);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    const uint8_t one[] = "one";
    printf("[client] call: %d\n",
           uvrpc_client_call(client, "echo", one, sizeof(one), on_answer, "call"));

    const uint8_t note[] = "fire and forget";
    printf("[client] oneway: %d\n",
           uvrpc_client_call_oneway(client, "note", note, sizeof(note)));

    const char* methods[2] = {"echo", "echo"};
    const uint8_t* params[2] = {(const uint8_t*)"b0", (const uint8_t*)"b1"};
    size_t sizes[2] = {3, 3};
    uvrpc_callback_t callbacks[2] = {on_answer, on_answer};
    void* contexts[2] = {"batch 0", "batch 1"};
    printf("[client] batch: %d\n",
           uvrpc_client_call_batch(client, methods, params, sizes, callbacks,
                                   contexts, 2));

    for (int i = 0; i < 200 && answers < 3; i++) uv_run(&loop, UV_RUN_NOWAIT);
    printf("[main] answers=%d pending=%d\n", answers,
           uvrpc_client_get_pending_count(client));

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    uvbus_loop_registry_free(registry);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    printf("[main] loop close=%d\n", uv_loop_close(&loop));
    return 0;
}
