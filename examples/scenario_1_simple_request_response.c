/**
 * Scenario 1: Simple Request-Response
 * 
 * When to use:
 * - Query operations (e.g. fetching user info)
 * - Computation (e.g. addition, subtraction)
 * - Status checks (e.g. checking service health)
 * 
 * Characteristics:
 * - One request maps to one response
 * - The most common RPC pattern
 * - Sends the response with uvrpc_request_send_response()
 */

#include <uvrpc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Server side: simple addition */
static void add_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    
    if (req->params_size == 8) {
        int32_t a = *(int32_t*)req->params;
        int32_t b = *(int32_t*)(req->params + 4);
        int32_t result = a + b;
        
        printf("[SERVER] Adding: %d + %d = %d\n", a, b, result);
        fflush(stdout);
        
        // Send a single response (type=1, the last one)
        uvrpc_request_send_response(req, UVRPC_OK, (uint8_t*)&result, sizeof(result));
    }
}

/* Client context */
typedef struct {
    volatile int received;
    uv_loop_t* loop;
} client_context_t;

/* Client callback */
static void add_callback(uvrpc_response_t* resp, void* ctx) {
    client_context_t* context = (client_context_t*)ctx;
    
    if (resp->status == UVRPC_OK && resp->result_size == sizeof(int32_t)) {
        int32_t result = *(int32_t*)resp->result;
        printf("[CLIENT] Result: %d\n", result);
        fflush(stdout);
    }
    
    context->received = 1;
    uv_stop(context->loop);
}

/* A connected client keeps the loop referenced, so UV_RUN_DEFAULT never
 * returns in a demo that owns both ends. Pump one batch at a time instead. */
static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(5000);
    }
}

/* Connect callback */
static void on_connect(int status, void* ctx) {
    (void)ctx;
    if (status == 0) {
        printf("[CLIENT] Connected successfully\n");
        fflush(stdout);
    } else {
        printf("[CLIENT] Connection failed: %d\n", status);
        fflush(stdout);
    }
}

int main(int argc, char** argv) {
    const char* address = argc > 1 ? argv[1] : "tcp://127.0.0.1:5556";
    
    printf("=== Scenario 1: Simple Request-Response ===\n");
    printf("Pattern: One request -> One response\n");
    printf("Use case: Query, calculation, status check\n\n");
    
    uv_loop_t loop;
    uv_loop_init(&loop);
    
    /* Create the server */
    uvrpc_config_t* server_config = uvrpc_config_new();
    uvrpc_config_set_loop(server_config, &loop);
    uvrpc_config_set_address(server_config, address);
    
    uvrpc_server_t* server = uvrpc_server_create(server_config);
    printf("[MAIN] Server created\n");
    fflush(stdout);
    
    uvrpc_server_register(server, "Add", add_handler, NULL);
    printf("[MAIN] Handler registered\n");
    fflush(stdout);
    
    uvrpc_server_start(server);
    printf("[MAIN] Server started\n");
    fflush(stdout);
    
    /* Create the client */
    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, address);
    
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    uvrpc_client_connect_with_callback(client, on_connect, NULL);
    
    /* Client context */
    client_context_t ctx = {0, &loop};
    
    /* Run the event loop briefly to let the connection establish */
    pump(&loop, 100);
    
    /* Send the add request */
    int32_t params[2] = {10, 20};
    printf("[CLIENT] Calling Add(10, 20)...\n");
    fflush(stdout);
    uvrpc_client_call(client, "Add", (uint8_t*)params, sizeof(params), add_callback, &ctx);
    
    /* Run the event loop; exit via uv_stop once the response arrives */
    int iterations = 0;
    while (!ctx.received && iterations < 200) {
        pump(&loop, 1);
        iterations++;
    }
    
    /* Cleanup */
    uvrpc_client_free(client);
    uvrpc_server_free(server);
    uvrpc_config_free(server_config);
    uvrpc_config_free(client_config);
    uv_loop_close(&loop);
    
    printf("=== Demo Complete ===\n");
    return 0;
}
