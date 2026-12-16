/**
 * Scenario 5: Mixed Mode
 * 
 * When to use:
 * - Complex applications that need several RPC patterns
 * - RESTful API style services
 * - Microservice architectures
 * 
 * Characteristics:
 * - Uses request-response, streaming, oneway and broadcast together
 * - Pick the pattern that fits each business need
 * - Flexible architecture design
 */

#include <uvrpc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Handler 1: user query (request-response) */
static void get_user_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    
    const char* user_id = (const char*)req->params;
    char user_info[256];
    snprintf(user_info, sizeof(user_info), "User: %s, Role: Admin, Active: yes", user_id);
    
    printf("[API] GET /user/%s\n", user_id);
    uvrpc_request_send_response(req, UVRPC_OK, (uint8_t*)user_info, strlen(user_info) + 1);
}

/* Handler 2: logging (oneway) */
static void log_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    
    if (req->params_size > 0) {
        printf("[API] POST /log: %s\n", (char*)req->params);
        // oneway: no response is sent
    }
}

/* Handler 3: streaming data download (streaming) */
static void download_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    
    printf("[API] GET /download (streaming)\n");
    
    /* Simulate a 5MB file sent in 50 chunks */
    int total_chunks = 50;
    for (int i = 0; i < total_chunks; i++) {
        char chunk[128];
        snprintf(chunk, sizeof(chunk), "Data chunk %d of %d (100KB each)", i + 1, total_chunks);
        
        if (i < total_chunks - 1) {
            uvrpc_request_send_response_more(req, (uint8_t*)chunk, strlen(chunk) + 1);
        } else {
            uvrpc_request_send_response(req, UVRPC_OK, (uint8_t*)chunk, strlen(chunk) + 1);
        }
        
        usleep(5000);  // 5ms delay
    }
    
    printf("[API] Download complete: 50 chunks sent\n");
}

/* Handler 4: system notification (broadcast) */
static void notify_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    
    if (req->params_size > 0) {
        char* notification = (char*)req->params;
        printf("[API] POST /notify: %s\n", notification);
        uvrpc_request_send_response(req, UVRPC_OK, (uint8_t*)notification, strlen(notification) + 1);
    }
}

/* Client context */
typedef struct {
    int test_count;
    uv_loop_t* loop;
} client_context_t;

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

/* Test callback */
static void test_callback(uvrpc_response_t* resp, void* ctx) {
    client_context_t* context = (client_context_t*)ctx;
    context->test_count++;
    
    if (resp->status == UVRPC_OK) {
        printf("[CLIENT] Test %d completed\n", context->test_count);
fflush(stdout);
    }
    
    /* Stop once all tests are done */
    if (context->test_count >= 4) {
        uv_stop(context->loop);
    }
}

/* A connected client keeps the loop referenced, so UV_RUN_DEFAULT never
 * returns in a demo that owns both ends. Pump one batch at a time instead. */
static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(5000);
    }
}

int main(int argc, char** argv) {
    const char* address = argc > 1 ? argv[1] : "tcp://127.0.0.1:5560";
    
    printf("=== Scenario 5: Mixed Mode API ===\n");
    printf("Pattern: Combining all RPC modes\n");
    printf("Use case: RESTful API, microservices\n\n");
    
    uv_loop_t loop;
    uv_loop_init(&loop);
    
    /* Create the API server */
    uvrpc_config_t* server_config = uvrpc_config_new();
    uvrpc_config_set_loop(server_config, &loop);
    uvrpc_config_set_address(server_config, address);
    
    uvrpc_server_t* server = uvrpc_server_create(server_config);
    uvrpc_server_register(server, "GET:/user", get_user_handler, NULL);
    uvrpc_server_register(server, "POST:/log", log_handler, NULL);
    uvrpc_server_register(server, "GET:/download", download_handler, NULL);
    uvrpc_server_register(server, "POST:/notify", notify_handler, NULL);
    uvrpc_server_start(server);
    
    printf("[SETUP] API server started\n\n");
fflush(stdout);
    
    /* Create the client */
    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, address);
    
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    
    /* Client context */
    client_context_t ctx = {0, &loop};
    
    uvrpc_client_connect_with_callback(client, on_connect, NULL);
    printf("[SETUP] Client connected\n\n");
    
    /* Test 1: user query (request-response) */
    printf("[TEST 1] User query (Request-Response)\n");
    const char* user_id = "user123";
    uvrpc_client_call(client, "GET:/user", (uint8_t*)user_id, strlen(user_id) + 1,
                     test_callback, &ctx);
    pump(&loop, 20);
    
    /* Test 2: logging (oneway) */
    printf("\n[TEST 2] Log submission (Oneway)\n");
    const char* log_msg = "User performed action at timestamp 1234567890";
    uvrpc_client_call(client, "POST:/log", (uint8_t*)log_msg, strlen(log_msg) + 1,
                     test_callback, &ctx);
    pump(&loop, 20);
    
    /* Test 3: file download (streaming) */
    printf("\n[TEST 3] File download (Streaming)\n");
    const char* file_path = "/path/to/large_file.zip";
    uvrpc_client_call(client, "GET:/download", (uint8_t*)file_path, strlen(file_path) + 1,
                     test_callback, &ctx);
    pump(&loop, 20);
    
    /* Test 4: system notification (broadcast) */
    printf("\n[TEST 4] System notification (Broadcast)\n");
    const char* notification = "System maintenance scheduled at 02:00 UTC";
    uvrpc_client_call(client, "POST:/notify", (uint8_t*)notification, strlen(notification) + 1,
                     test_callback, &ctx);
    pump(&loop, 20);
    
    /* Run the event loop; exit via uv_stop once all tests are done */
    int iterations = 0;
    while (ctx.test_count < 4 && iterations < 200) {
        pump(&loop, 1);
        iterations++;
    }
    
    /* Cleanup */
    uvrpc_client_free(client);
    uvrpc_config_free(client_config);
    uvrpc_server_free(server);
    uvrpc_config_free(server_config);
    uv_loop_close(&loop);
    
    printf("\n=== Demo Complete ===\n");
    return 0;
}
