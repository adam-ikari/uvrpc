/**
 * @file uvbus_simple_test.c
 * @brief Simple UVBus test to verify basic functionality
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>
#include "../include/uvbus.h"
#include "free_port.h"

static int server_recv_count = 0;
static int client_recv_count = 0;

static void server_recv(const uint8_t* data, size_t size, void* client_ctx, void* server_ctx) {
    server_recv_count++;
    printf("Server received: %zu bytes\n", size);
}

static void client_recv(const uint8_t* data, size_t size, void* client_ctx, void* server_ctx) {
    client_recv_count++;
    printf("Client received: %zu bytes\n", size);
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    /* OS-assigned port: a fixed literal collides with a parallel test run or
     * a stale listener, and listen() then fails with -6 for reasons that have
     * nothing to do with what this test checks. */
    int port = acceptance_free_port();
    if (port <= 0) {
        printf("ERROR: could not obtain a free port\n");
        uv_loop_close(&loop);
        return 1;
    }
    char address[64];
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);

    /* Create server */
    uvbus_config_t* server_config = uvbus_config_new();
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_TCP);
    uvbus_config_set_address(server_config, address);
    uvbus_config_set_recv_callback(server_config, server_recv, NULL);

    uvbus_t* server = uvbus_server_new(server_config);
    if (!server) {
        printf("ERROR: Failed to create server\n");
        return 1;
    }
    printf("Server created\n");

    uvbus_error_t result = uvbus_listen(server);
    if (result != UVBUS_OK) {
        printf("ERROR: Failed to listen: %d\n", result);
        return 1;
    }
    printf("Server listening\n");

    /* Create client */
    uvbus_config_t* client_config = uvbus_config_new();
    uvbus_config_set_loop(client_config, &loop);
    uvbus_config_set_transport(client_config, UVBUS_TRANSPORT_TCP);
    uvbus_config_set_address(client_config, address);
    uvbus_config_set_recv_callback(client_config, client_recv, NULL);

    uvbus_t* client = uvbus_client_new(client_config);
    if (!client) {
        printf("ERROR: Failed to create client\n");
        return 1;
    }
    printf("Client created\n");

    result = uvbus_connect(client);
    if (result != UVBUS_OK) {
        printf("ERROR: Failed to connect: %d\n", result);
    }
    printf("Client connecting...\n");

    /* Wait for connection (UV_RUN_NOWAIT: non-blocking pump + sleep, so a live
     * TCP connection does not make uv_run block forever). */
    for (int i = 0; i < 100; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(10000);
    }

    if (!uvbus_is_connected(client)) {
        printf("WARNING: Client not connected after 1 second\n");
    } else {
        printf("Client connected\n");
    }

    /* Send data */
    const char* msg = "Hello UVBus!";
    result = uvbus_client_send(client, (const uint8_t*)msg, strlen(msg));
    if (result != UVBUS_OK) {
        printf("ERROR: Failed to send: %d\n", result);
    } else {
        printf("Data sent\n");
    }

    /* Wait until the server has actually received the message, not for a
     * fixed time: the old fixed wait printed "Server received: 0" and then
     * returned 0 anyway, so the test passed whether or not anything arrived. */
    int iterations = 0;
    while (server_recv_count == 0 && iterations < 100) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(10000);
        iterations++;
    }

    printf("\nResults:\n");
    printf("Server received: %d\n", server_recv_count);
    printf("Client received: %d\n", client_recv_count);

    /* Cleanup */
    /* Reclaiming the client and server structs is deferred to uv_close
     * callbacks, which only run while the loop is pumped. */
    uvbus_free(client);
    uvbus_free(server);
    while (uv_loop_alive(&loop)) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    uvbus_config_free(client_config);
    uvbus_config_free(server_config);

    /* Reclaiming the transport and its per-connection structs is deferred to
     * uv_close callbacks, which only run while the loop is pumped. */
    while (uv_loop_alive(&loop)) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    uv_loop_close(&loop);

    printf("Test complete\n");
    /* The client sends but the server does not echo, so client_recv_count is
     * expected to stay 0; delivery to the server is the thing being tested. */
    return server_recv_count > 0 ? 0 : 1;
}
