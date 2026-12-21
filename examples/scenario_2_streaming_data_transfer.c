/**
 * Scenario 2: Streaming Data Transfer
 * 
 * When to use:
 * - Large file transfer (sent in chunks)
 * - Real-time data streams (e.g. logs, sensor data)
 * - Paged query results
 * - Batch data processing
 * 
 * Characteristics:
 * - One request maps to multiple responses
 * - Intermediate responses via uvrpc_request_send_response_more()
 * - Final response via uvrpc_request_send_response()
 * - The client detects them with uvrpc_response_is_stream_more() and uvrpc_response_is_stream_end()
 */

#include <uvrpc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define CHUNK_SIZE 1024

/* Server side: simulate a large file transfer */
static void file_transfer_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    
    printf("[SERVER] Starting file transfer, msgid=%u\n", req->msgid);
    fflush(stdout);
    
    /* Simulate a 10KB file sent in 10 chunks */
    int total_chunks = 10;
    for (int i = 0; i < total_chunks; i++) {
        char chunk[CHUNK_SIZE];
        snprintf(chunk, sizeof(chunk), "File chunk %d of %d (data...)", i + 1, total_chunks);
        
        if (i < total_chunks - 1) {
            // Send an intermediate chunk (type=2, more to come)
            printf("[SERVER] Sending chunk %d (more)\n", i + 1);
            fflush(stdout);
            uvrpc_request_send_response_more(req, (uint8_t*)chunk, strlen(chunk) + 1);
        } else {
            // Send the last chunk (type=1, end)
            printf("[SERVER] Sending chunk %d (last)\n", i + 1);
            fflush(stdout);
            uvrpc_request_send_response(req, UVRPC_OK, (uint8_t*)chunk, strlen(chunk) + 1);
        }
        
        usleep(10000);  // 10ms delay to simulate network transfer
    }
    
    printf("[SERVER] File transfer complete\n");
    fflush(stdout);
}

/* Client context */
typedef struct {
    int chunks_received;
    int total_bytes;
    uv_loop_t* loop;
} client_context_t;

/* Client callback */
static void file_callback(uvrpc_response_t* resp, void* ctx) {
    client_context_t* context = (client_context_t*)ctx;
    
    if (uvrpc_response_is_stream_more(resp)) {
        context->chunks_received++;
        context->total_bytes += resp->result_size;
        printf("[CLIENT] Received chunk %d: %zu bytes\n", context->chunks_received, resp->result_size);
        fflush(stdout);
    } else if (uvrpc_response_is_stream_end(resp)) {
        context->chunks_received++;
        context->total_bytes += resp->result_size;
        printf("[CLIENT] Received final chunk %d: %zu bytes\n", context->chunks_received, resp->result_size);
        printf("[CLIENT] Transfer complete: %d chunks, %d total bytes\n", context->chunks_received, context->total_bytes);
        fflush(stdout);
        uv_stop(context->loop);  /* Stop the loop after stream end */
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

/* A connected client keeps the loop referenced, so UV_RUN_DEFAULT never
 * returns in a demo that owns both ends. Pump one batch at a time instead. */
static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(5000);
    }
}

int main(int argc, char** argv) {
    const char* address = argc > 1 ? argv[1] : "tcp://127.0.0.1:5557";
    
    printf("=== Scenario 2: Streaming Data Transfer ===\n");
    printf("Pattern: One request -> Multiple responses\n");
    printf("Use case: File transfer, real-time data, pagination\n\n");
    
    uv_loop_t loop;
    uv_loop_init(&loop);
    
    /* Create the server */
    uvrpc_config_t* server_config = uvrpc_config_new();
    uvrpc_config_set_loop(server_config, &loop);
    uvrpc_config_set_address(server_config, address);
    
    uvrpc_server_t* server = uvrpc_server_create(server_config);
    uvrpc_server_register(server, "FileTransfer", file_transfer_handler, NULL);
    uvrpc_server_start(server);
    
    /* Create the client */
    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, address);
    
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    uvrpc_client_connect_with_callback(client, on_connect, NULL);
    
    /* Client context */
    client_context_t ctx = {0, 0, &loop};
    
    /* Run the event loop briefly to let the connection establish */
    pump(&loop, 100);
    
    /* Send the file transfer request */
    const char* params = "file:large_file.dat";
    printf("[CLIENT] Requesting file transfer...\n");
    fflush(stdout);
    uvrpc_client_call(client, "FileTransfer", (uint8_t*)params, strlen(params) + 1,
                     file_callback, &ctx);
    
    /* Run the event loop; exit via uv_stop once the stream end marker arrives */
    int iterations = 0;
    while (ctx.chunks_received < 10 && iterations < 400) {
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
