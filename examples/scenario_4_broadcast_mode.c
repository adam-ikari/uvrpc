/**
 * Scenario 4: Broadcast Mode
 * 
 * When to use:
 * - Message push (e.g. news, notifications)
 * - Event broadcast (e.g. system alerts)
 * - Real-time status updates (e.g. stock prices)
 * - Multi-subscriber systems
 * 
 * Characteristics:
 * - One publisher, many subscribers
 * - The publisher does not care how many subscribers there are
 * - Subscribers can join/leave at any time
 * - Uses the UDP transport
 */

#include <uvrpc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Server side: message publisher */
static void publish_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    
    if (req->params_size > 0) {
        char* message = (char*)req->params;
        printf("[PUBLISHER] Broadcasting: %s\n", message);
        
        // Broadcast mode: send once, every subscriber receives it
        uvrpc_request_send_response(req, UVRPC_OK, (uint8_t*)message, strlen(message) + 1);
    }
}

/* Subscriber context */
typedef struct {
    const char* subscriber_id;
    int messages_received;
    uv_loop_t* loop;
} subscriber_context_t;

/* Subscriber callback */
static void subscriber_callback(uvrpc_response_t* resp, void* ctx) {
    subscriber_context_t* context = (subscriber_context_t*)ctx;
    
    if (resp->status == UVRPC_OK && resp->result && resp->result_size > 0) {
        printf("[SUBSCRIBER %s] Received broadcast: %s\n", 
               context->subscriber_id ? context->subscriber_id : "unknown",
               (char*)resp->result);
        fflush(stdout);
        context->messages_received++;
        
        /* Stop after each subscriber has received 3 messages */
        if (context->messages_received >= 3) {
            uv_stop(context->loop);
        }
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
    const char* address = argc > 1 ? argv[1] : "tcp://127.0.0.1:5559";
    
    printf("=== Scenario 4: Broadcast Mode ===\n");
    printf("Pattern: One publisher -> Multiple subscribers\n");
    printf("Use case: News, notifications, real-time updates\n\n");
    
    uv_loop_t loop;
    uv_loop_init(&loop);
    
    /* Create the publisher server */
    uvrpc_config_t* publisher_config = uvrpc_config_new();
    uvrpc_config_set_loop(publisher_config, &loop);
    uvrpc_config_set_address(publisher_config, address);
    
    uvrpc_server_t* publisher = uvrpc_server_create(publisher_config);
    uvrpc_server_register(publisher, "Broadcast", publish_handler, NULL);
    uvrpc_server_start(publisher);
    printf("[SETUP] Publisher started on %s\n\n", address);
    
    /* Create subscriber 1 */
    uvrpc_config_t* sub1_config = uvrpc_config_new();
    uvrpc_config_set_loop(sub1_config, &loop);
    uvrpc_config_set_address(sub1_config, address);
    
    /* Subscriber context */
    subscriber_context_t sub1_ctx = {"Subscriber1", 0, &loop};
    subscriber_context_t sub2_ctx = {"Subscriber2", 0, &loop};
    
    uvrpc_client_t* sub1 = uvrpc_client_create(sub1_config);
    uvrpc_client_connect_with_callback(sub1, on_connect, "Subscriber1");
    printf("[SETUP] Subscriber 1 connected\n");
    
    /* Create subscriber 2 */
    uvrpc_config_t* sub2_config = uvrpc_config_new();
    uvrpc_config_set_loop(sub2_config, &loop);
    uvrpc_config_set_address(sub2_config, address);
    
    uvrpc_client_t* sub2 = uvrpc_client_create(sub2_config);
    uvrpc_client_connect_with_callback(sub2, on_connect, "Subscriber2");
    printf("[SETUP] Subscriber 2 connected\n\n");
    
    /* Publish a message */
    printf("[PUBLISHER] Broadcasting 3 messages...\n");
    for (int i = 0; i < 3; i++) {
        char message[128];
        snprintf(message, sizeof(message), "Broadcast message #%d - %s", 
                 i + 1, "System update available");
        
        uvrpc_client_call(sub1, "Broadcast", (uint8_t*)message, strlen(message) + 1,
                         subscriber_callback, &sub1_ctx);
        uvrpc_client_call(sub2, "Broadcast", (uint8_t*)message, strlen(message) + 1,
                         subscriber_callback, &sub2_ctx);
        
        sleep(1);
    }
    
    /* Run the event loop; exit via uv_stop once all broadcasts arrive */
    int iterations = 0;
    while ((sub1_ctx.messages_received < 3 || sub2_ctx.messages_received < 3) && iterations < 200) {
        pump(&loop, 1);
        iterations++;
    }
    
    /* Cleanup */
    uvrpc_client_free(sub2);
    uvrpc_config_free(sub2_config);
    uvrpc_client_free(sub1);
    uvrpc_config_free(sub1_config);
    uvrpc_server_free(publisher);
    uvrpc_config_free(publisher_config);
    uv_loop_close(&loop);
    
    printf("=== Demo Complete ===\n");
    return 0;
}
