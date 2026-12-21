#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../include/uvrpc.h"

static int request_count = 0;

static void add_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    int32_t sum = 0;
    if (req->params && req->params_size >= sizeof(int32_t) * 2) {
        int32_t a, b;
        memcpy(&a, req->params, sizeof(a));
        memcpy(&b, req->params + sizeof(a), sizeof(b));
        sum = a + b;
    }
    uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)&sum, sizeof(sum));
    uvrpc_request_free(req);
}

void test_callback(uvrpc_response_t* resp, void* data) {
    (void)resp;
    (void)data;
    request_count++;
    printf("Request #%d received response\n", request_count);
    fflush(stdout);
}

int main(void) {
    printf("=== UVRPC 10 Requests Test ===\n");
    
    /* Create event loop */
    uv_loop_t loop;
    uv_loop_init(&loop);
    
    /* Self-contained: run the server on the same loop. The old address had no
     * tcp:// prefix and no server at all, so every call came back NOT_CONNECTED. */
    const char* address = "tcp://127.0.0.1:5561";
    uvrpc_config_t* server_config = uvrpc_config_new();
    uvrpc_config_set_loop(server_config, &loop);
    uvrpc_config_set_address(server_config, address);
    uvrpc_server_t* server = uvrpc_server_create(server_config);
    uvrpc_config_free(server_config);
    uvrpc_server_register(server, "Add", add_handler, NULL);
    uvrpc_server_start(server);

    /* Create client */
    uvrpc_config_t* config = uvrpc_config_new();
    uvrpc_config_set_loop(config, &loop);
    uvrpc_config_set_address(config, address);
    
    /* Set concurrency to 10 */
    uvrpc_config_set_max_concurrent(config, 10);
    uvrpc_config_set_max_pending_callbacks(config, 10);
    
    uvrpc_client_t* client = uvrpc_client_create(config);
    uvrpc_config_free(config);
    
    if (!client) {
        printf("Failed to create client\n");
        return 1;
    }
    
    /* Connect */
    if (uvrpc_client_connect(client) != UVRPC_OK) {
        printf("Failed to connect\n");
        uvrpc_client_free(client);
        return 1;
    }
    
    printf("Connected!\n");
    fflush(stdout);
    
    /* Give the async connect a few turns. UV_RUN_DEFAULT would stay blocked
     * because the connected client keeps the loop referenced. */
    for (int i = 0; i < 50; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(5000);
    }
    
    /* Send 10 requests */
    printf("Sending 10 requests...\n");
    for (int i = 0; i < 10; i++) {
        int32_t params[2] = {i, i+1};
        int ret = uvrpc_client_call(client, "Add", (uint8_t*)params, sizeof(params), test_callback, NULL);
        printf("Request #%d: ret=%d\n", i, ret);
        fflush(stdout);
    }
    
    printf("Sent all requests. Running event loop...\n");
    fflush(stdout);
    
    /* Run event loop to process responses */
    int iterations = 0;
    while (request_count < 10 && iterations < 200) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(5000);
        iterations++;
    }
    
    printf("\n=== Results ===\n");
    printf("Requests sent: 10\n");
    printf("Responses received: %d\n", request_count);
    printf("Event loop iterations: %d\n", iterations);
    printf("Result: %s\n", (request_count == 10) ? "PASS" : "FAIL");
    
    /* Cleanup */
    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    for (int i = 0; i < 20; i++) {
        if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break;
    }
    uv_loop_close(&loop);
    
    return (request_count == 10) ? 0 : 1;
}
