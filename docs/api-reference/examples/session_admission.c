/* stop() closes admission, not the listener: an admitted client keeps being
 * served, a new one is refused with INVALID_STATE, and start() reopens. */
#include <stdio.h>
#include <string.h>

#include <uv.h>

#include "uvrpc.h"

static int answers;
static int last_status;

static void echo_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
}

static void on_answer(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    last_status = resp->status;
    answers++;
}

/* Sends one call and waits for its answer. */
static void call_once(uv_loop_t* loop, uvrpc_client_t* client, const char* text) {
    answers = 0;
    last_status = 12345;
    uvrpc_client_call(client, "echo", (const uint8_t*)text, strlen(text) + 1,
                      on_answer, NULL);
    for (int i = 0; i < 200 && answers == 0; i++) uv_run(loop, UV_RUN_NOWAIT);
    printf("[main] call %-12s answered=%d status=%d\n", text, answers, last_status);
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://api-session");

    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_server_register(server, "echo", echo_handler, NULL);
    uvrpc_server_start(server);

    uvrpc_client_t* first = uvrpc_client_create(cfg);
    uvrpc_client_connect(first);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    call_once(&loop, first, "admitted");

    uvrpc_server_stop(server);
    printf("[main] server stopped (admission closed, listener bound)\n");

    uvrpc_client_t* second = uvrpc_client_create(cfg);
    uvrpc_client_connect(second);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    call_once(&loop, second, "new client");
    call_once(&loop, first, "old client");

    uvrpc_server_start(server);
    printf("[main] server started again\n");
    call_once(&loop, second, "after start");

    uvrpc_client_free(first);
    uvrpc_client_free(second);
    uvrpc_server_free(server);
    uvrpc_config_free(cfg);
    uvbus_loop_registry_free(registry);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    printf("[main] loop close=%d\n", uv_loop_close(&loop));
    return 0;
}
