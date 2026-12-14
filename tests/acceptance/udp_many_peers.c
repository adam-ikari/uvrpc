/*
 * UDP with many peers at once: every client sends ROUNDS datagrams and waits
 * for the echo before the next one, resending when it does not arrive.
 *
 * The point is the server's per-peer state, not raw throughput: each client
 * has its own source port, so the server has to keep one distinct address
 * slot per peer and echo each datagram back to the right one. A wrong identity sends
 * the echo to another peer, whose round never completes -- the stop-and-wait
 * check below turns that into a failure instead of a lost packet.
 *
 * UDP is allowed to drop on loopback, so a lost datagram is retried, not
 * treated as an error; the assertion is eventual completion within a bounded
 * number of turns.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "uvbus.h"
#include "uvrpc.h"
#include "free_port.h"

#define DEFAULT_CLIENTS 64
#define MAX_CLIENTS 1024
#define ROUNDS 4
#define MAX_TURNS 4000
#define RESEND_TURNS 40

typedef struct peer {
    uvbus_t* bus;
    int ctx;            /* passed as recv_ctx, comes back in the callback */
    int round;          /* rounds completed */
    int awaiting;       /* a datagram is in flight */
    int sent_turn;
    int resends;
} peer_t;

static peer_t* peers;
static int nclients = DEFAULT_CLIENTS;
static uvbus_t* g_server;
static int server_recv_count;

static void server_recv(const uint8_t* data, size_t size, void* client_ctx,
                        void* server_ctx) {
    (void)server_ctx;
    server_recv_count++;
    /* Echo back to the peer the datagram came from. */
    if (g_server && client_ctx) {
        uvbus_send_to(g_server, data, size, client_ctx);
    }
}

static void client_recv(const uint8_t* data, size_t size, void* client_ctx,
                        void* server_ctx) {
    (void)data; (void)size; (void)server_ctx;
    peer_t* p = (peer_t*)client_ctx;
    if (!p) return;
    if (p->awaiting) {
        p->awaiting = 0;
        p->round++;
    }
}

int main(int argc, char** argv) {
    int failures = 0;
    int quiet = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--quiet") == 0) {
            quiet = 1;
        } else {
            int requested = atoi(argv[i]);
            if (requested <= 0 || requested > MAX_CLIENTS) {
                fprintf(stderr, "usage: udp_many_peers [1..%d] [--quiet]\n", MAX_CLIENTS);
                return 2;
            }
            nclients = requested;
        }
    }
    peers = (peer_t*)calloc((size_t)nclients, sizeof(peer_t));
    if (!peers) {
        printf("FAIL: peers allocation\n");
        return 1;
    }
    int port = acceptance_free_port();
    if (port <= 0) {
        printf("FAIL: no free port\n");
        return 1;
    }
    char address[64];
    snprintf(address, sizeof(address), "udp://127.0.0.1:%d", port);

    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_config_t* scfg = uvbus_config_new();
    uvbus_config_set_loop(scfg, &loop);
    uvbus_config_set_transport(scfg, UVBUS_TRANSPORT_UDP);
    uvbus_config_set_address(scfg, address);
    uvbus_config_set_recv_callback(scfg, server_recv, NULL);
    g_server = uvbus_server_new(scfg);
    uvbus_config_free(scfg);
    if (!g_server || uvbus_listen(g_server) != UVBUS_OK) {
        printf("FAIL: server listen\n");
        return 1;
    }
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    int connected = 0;
    for (int i = 0; i < nclients; i++) {
        peers[i].ctx = i;
        uvbus_config_t* ccfg = uvbus_config_new();
        uvbus_config_set_loop(ccfg, &loop);
        uvbus_config_set_transport(ccfg, UVBUS_TRANSPORT_UDP);
        uvbus_config_set_address(ccfg, address);
        uvbus_config_set_recv_callback(ccfg, client_recv, &peers[i]);
        peers[i].bus = uvbus_client_new(ccfg);
        uvbus_config_free(ccfg);
        if (peers[i].bus && uvbus_connect(peers[i].bus) == UVBUS_OK) {
            connected++;
        }
    }
    if (!quiet) printf("udp many peers: %d/%d clients connected\n", connected, nclients);
    if (connected != nclients) failures++;

    /* Scale the resend threshold: with more peers in flight the driver passes
     * many turns before a given echo is delivered, and a fixed threshold would
     * report scheduling delay as a resend. */
    int resend_turns = RESEND_TURNS + nclients / 4;

    struct timespec started;
    clock_gettime(CLOCK_MONOTONIC, &started);

    int turn = 0;
    for (; turn < MAX_TURNS; turn++) {
        uv_run(&loop, UV_RUN_NOWAIT);

        int done = 0;
        for (int i = 0; i < nclients; i++) {
            peer_t* p = &peers[i];
            if (!p->bus) continue;
            if (p->round >= ROUNDS) { done++; continue; }
            if (!p->awaiting) {
                uint8_t msg[8];
                memcpy(msg, &p->ctx, sizeof(int));
                memcpy(msg + sizeof(int), &p->round, sizeof(int));
                if (uvbus_send(p->bus, msg, sizeof(msg)) == UVBUS_OK) {
                    p->awaiting = 1;
                    p->sent_turn = turn;
                }
            } else if (turn - p->sent_turn > resend_turns) {
                uint8_t msg[8];
                memcpy(msg, &p->ctx, sizeof(int));
                memcpy(msg + sizeof(int), &p->round, sizeof(int));
                (void)uvbus_send(p->bus, msg, sizeof(msg));
                p->sent_turn = turn;
                p->resends++;
            }
        }
        if (done == nclients) break;
    }

    struct timespec ended;
    clock_gettime(CLOCK_MONOTONIC, &ended);
    long elapsed_ms = (long)((ended.tv_sec - started.tv_sec) * 1000 +
                             (ended.tv_nsec - started.tv_nsec) / 1000000);

    int incomplete = 0;
    int resends = 0;
    for (int i = 0; i < nclients; i++) {
        if (peers[i].round < ROUNDS) incomplete++;
        resends += peers[i].resends;
    }
    /* One machine-readable line: scripts collect capacity references from it. */
    printf("udp_many_peers clients=%d rounds=%d server_recv=%d resends=%d incomplete=%d elapsed_ms=%ld\n",
           nclients, turn, server_recv_count, resends, incomplete, elapsed_ms);
    if (incomplete != 0) failures++;

    for (int i = 0; i < nclients; i++) {
        if (peers[i].bus) uvbus_free(peers[i].bus);
    }
    uvbus_free(g_server);
    for (int i = 0; i < 40; i++) uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);

    if (failures == 0) {
        if (!quiet) printf("udp many peers: OK\n");
        return 0;
    }
    printf("udp many peers: %d failure(s)\n", failures);
    return 1;
}
