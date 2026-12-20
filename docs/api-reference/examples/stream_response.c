/* One request, several response frames: uvrpc_response_send_stream() with
 * is_last = 0 sends a ResponseMore chunk, is_last = 1 ends the stream. */
#include <stdio.h>
#include <string.h>

#include <uv.h>

#include "uvrpc.h"

static int chunks;
static int ended;

static void stream_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    const char* parts[3] = {"alpha", "beta", "gamma"};
    for (int i = 0; i < 3; i++) {
        int is_last = (i == 2);
        printf("[server] sending %s (%s)\n", parts[i], is_last ? "last" : "more");
        uvrpc_response_send_stream(req, (const uint8_t*)parts[i],
                                   strlen(parts[i]) + 1, is_last);
    }
}

static void on_chunk(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    if (uvrpc_response_is_stream_more(resp)) {
        printf("[client] more: %.*s\n", (int)resp->result_size, (char*)resp->result);
        chunks++;
    } else if (uvrpc_response_is_stream_end(resp)) {
        printf("[client] end:  %.*s\n", (int)resp->result_size, (char*)resp->result);
        chunks++;
        ended++;
    }
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://api-stream");

    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_server_register(server, "stream", stream_handler, NULL);
    uvrpc_server_start(server);

    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    uvrpc_client_connect(client);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    uvrpc_client_call(client, "stream", NULL, 0, on_chunk, NULL);
    for (int i = 0; i < 200 && ended == 0; i++) uv_run(&loop, UV_RUN_NOWAIT);
    printf("[main] chunks=%d ended=%d\n", chunks, ended);

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    uvbus_loop_registry_free(registry);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    printf("[main] loop close=%d\n", uv_loop_close(&loop));
    return 0;
}
