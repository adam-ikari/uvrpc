/*
 * Negative test for the "accepted client could not start reading" branch.
 *
 * It has no natural trigger, so uv_read_start is wrapped and made to fail once
 * for the accepted connection. The branch must:
 *   - take the client back out of the transport's table (it was added just
 *     before the read started),
 *   - close the handle and leak nothing,
 *   - leave the server able to serve the next peer.
 *
 * The last point is the regression this pins: before 6160c5c the IPC mirror of
 * this branch was missing, so a peer that could never be read stayed counted
 * forever and max_clients locked the server. Running the same scenario on TCP
 * and IPC is what makes the next sibling divergence visible instead of latent.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <arpa/inet.h>
#include <uv.h>

#include "uvrpc.h"
#include "free_port.h"
#include "../../src/uvrpc_flatbuffers.h"

static int failures;
static int handler_calls;
static int fail_next_read_start;
static int fail_next_udp_recv_start;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

int __real_uv_read_start(uv_stream_t* stream, uv_alloc_cb alloc_cb,
                         uv_read_cb read_cb);

int __wrap_uv_read_start(uv_stream_t* stream, uv_alloc_cb alloc_cb,
                         uv_read_cb read_cb) {
    if (fail_next_read_start) {
        fail_next_read_start = 0;
        return UV_EINVAL;
    }
    return __real_uv_read_start(stream, alloc_cb, read_cb);
}

int __real_uv_udp_recv_start(uv_udp_t* handle, uv_alloc_cb alloc_cb,
                            uv_udp_recv_cb recv_cb);

int __wrap_uv_udp_recv_start(uv_udp_t* handle, uv_alloc_cb alloc_cb,
                            uv_udp_recv_cb recv_cb) {
    if (fail_next_udp_recv_start) {
        fail_next_udp_recv_start = 0;
        return UV_EINVAL;
    }
    return __real_uv_udp_recv_start(handle, alloc_cb, recv_cb);
}

static void ping_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    handler_calls++;
    static const uint8_t pong[4] = {'p', 'o', 'n', 'g'};
    uvrpc_request_send_response(req, UVRPC_OK, pong, sizeof(pong));
    uvrpc_request_free(req);
}

static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(2000);
    }
}

static int dial_tcp(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (connect(fd, (struct sockaddr*)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int dial_ipc(const char* path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (connect(fd, (struct sockaddr*)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Send one genuine request frame over a raw peer. */
static void send_request(int fd, const char* method) {
    uint8_t* encoded = NULL;
    size_t size = 0;
    if (uvrpc_encode_request(1, method, NULL, 0, &encoded, &size) != UVRPC_OK) {
        return;
    }
    uint8_t header[4] = {0, 0, 0, 0};
    size_t len = size;
    header[3] = (uint8_t)len;
    header[2] = (uint8_t)(len >> 8);
    header[1] = (uint8_t)(len >> 16);
    header[0] = (uint8_t)(len >> 24);
    if (write(fd, header, sizeof(header)) != (ssize_t)sizeof(header) ||
        write(fd, encoded, size) != (ssize_t)size) {
        printf("  (write to peer failed)\n");
    }
    free(encoded);
}

static void run_case(uvbus_transport_type_t type, const char* address,
                     int port, const char* ipc_path) {
    printf("transport %d\n", (int)type);
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, address);
    uvrpc_config_set_transport(cfg, type);
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL, "server created");
    if (!server) { uv_loop_close(&loop); return; }
    uvrpc_server_register(server, "ping", ping_handler, NULL);
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    pump(&loop, 20);

    /* 1. A peer whose read can never start. */
    int peer = (type == UVBUS_TRANSPORT_TCP) ? dial_tcp(port) : dial_ipc(ipc_path);
    check(peer >= 0, "raw peer connected");
    fail_next_read_start = 1;
    pump(&loop, 60);
    check(fail_next_read_start == 0, "the read-start failure was injected");
    pump(&loop, 20);
    check(uvrpc_server_get_client_count(server) == 0,
          "a peer that could not be read is not counted");
    if (peer >= 0) close(peer);
    pump(&loop, 10);

    /* 2. The server must still serve the next peer. */
    handler_calls = 0;
    int peer2 = (type == UVBUS_TRANSPORT_TCP) ? dial_tcp(port) : dial_ipc(ipc_path);
    check(peer2 >= 0, "second peer connected");
    if (peer2 >= 0) {
        send_request(peer2, "ping");
        for (int i = 0; i < 200 && handler_calls == 0; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(2000);
        }
        check(handler_calls == 1, "server still serves after a failed accept");
        close(peer2);
    }

    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    pump(&loop, 40);
    uv_loop_close(&loop);
}

static int udp_server_recv_count;
static int udp_client_recv_count;
static uvbus_t* g_udp_server;

static void udp_counting_recv(const uint8_t* data, size_t size, void* client_ctx,
                             void* server_ctx) {
    (void)server_ctx;
    udp_server_recv_count++;
    /* Echo back so the client direction is exercised too, not just delivery. */
    if (g_udp_server && client_ctx) {
        uvbus_send_to(g_udp_server, data, size, client_ctx);
    }
}

static void udp_client_counting_recv(const uint8_t* data, size_t size,
                                    void* client_ctx, void* server_ctx) {
    (void)data; (void)size; (void)client_ctx; (void)server_ctx;
    udp_client_recv_count++;
}

/* UDP has the same shape in two places: uv_udp_recv_start in server listen and
 * in client connect. Both close the embedded handle and return an error, and
 * the next attempt on the same bus must work -- end to end, not just bind. */
static void run_udp_case(void) {
    printf("transport %d\n", (int)UVBUS_TRANSPORT_UDP);
    /* Probe here, not once at startup: this case runs after the TCP and IPC
     * ones, and a port picked that long before binding is what a parallel
     * test takes (observed as UDP EADDRINUSE in a Debug run). */
    int port = acceptance_free_port();
    if (port <= 0) {
        printf("FAIL: no free port for udp\n");
        failures++;
        return;
    }
    uv_loop_t loop;
    uv_loop_init(&loop);
    char address[64];
    snprintf(address, sizeof(address), "udp://127.0.0.1:%d", port);

    /* Server: the first listen cannot start receiving. */
    uvbus_config_t* scfg = uvbus_config_new();
    uvbus_config_set_loop(scfg, &loop);
    uvbus_config_set_transport(scfg, UVBUS_TRANSPORT_UDP);
    uvbus_config_set_address(scfg, address);
    uvbus_config_set_recv_callback(scfg, udp_counting_recv, NULL);
    uvbus_t* server = uvbus_server_new(scfg);
    uvbus_config_free(scfg);
    check(server != NULL, "udp server bus created");
    if (!server) { uv_loop_close(&loop); return; }
    g_udp_server = server;

    fail_next_udp_recv_start = 1;
    check(uvbus_listen(server) == UVBUS_ERROR_IO,
          "udp listen reports IO when receive cannot start");
    check(fail_next_udp_recv_start == 0, "the udp listen failure was injected");
    pump(&loop, 20);
    check(uvbus_listen(server) == UVBUS_OK,
          "udp listen works on the next attempt");

    /* Client: the first connect cannot start receiving. */
    uvbus_config_t* ccfg = uvbus_config_new();
    uvbus_config_set_loop(ccfg, &loop);
    uvbus_config_set_transport(ccfg, UVBUS_TRANSPORT_UDP);
    uvbus_config_set_address(ccfg, address);
    uvbus_config_set_recv_callback(ccfg, udp_client_counting_recv, NULL);
    uvbus_t* client = uvbus_client_new(ccfg);
    uvbus_config_free(ccfg);
    check(client != NULL, "udp client bus created");
    if (client) {
        fail_next_udp_recv_start = 1;
        check(uvbus_connect(client) == UVBUS_ERROR_IO,
              "udp connect reports IO when receive cannot start");
        check(fail_next_udp_recv_start == 0, "the udp connect failure was injected");
        pump(&loop, 20);
        check(uvbus_connect(client) == UVBUS_OK,
              "udp connect works on the next attempt");

        /* Liveness end to end: a datagram after the retry must reach the
         * server's receive callback (the registration message is filtered
         * out before it, so the count is the payload). */
        udp_server_recv_count = 0;
        udp_client_recv_count = 0;
        uint8_t payload[8] = {9, 8, 7, 6, 5, 4, 3, 2};
        check(uvbus_send(client, payload, sizeof(payload)) == UVBUS_OK,
              "udp send after retry succeeds");
        for (int i = 0; i < 100 && udp_client_recv_count == 0; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(2000);
        }
        check(udp_server_recv_count == 1,
              "udp datagram reaches the server after retry");
        check(udp_client_recv_count == 1,
              "udp echo reaches the client after retry");
        uvbus_free(client);
    }

    g_udp_server = NULL;
    uvbus_free(server);
    pump(&loop, 40);
    uv_loop_close(&loop);
}

int main(void) {
    int port = acceptance_free_port();
    if (port <= 0) {
        printf("FAIL: no free port\n");
        return 1;
    }
    char tcp_address[64];
    snprintf(tcp_address, sizeof(tcp_address), "tcp://127.0.0.1:%d", port);
    run_case(UVBUS_TRANSPORT_TCP, tcp_address, port, NULL);

    char ipc_path[128];
    snprintf(ipc_path, sizeof(ipc_path), "/tmp/uvrpc-rs-%d.sock", (int)getpid());
    char ipc_address[160];
    snprintf(ipc_address, sizeof(ipc_address), "ipc://%s", ipc_path);
    unlink(ipc_path);
    run_case(UVBUS_TRANSPORT_IPC, ipc_address, 0, ipc_path);
    unlink(ipc_path);

    run_udp_case();

    if (failures == 0) {
        printf("review read-start failure: OK\n");
        return 0;
    }
    printf("review read-start failure: %d failure(s)\n", failures);
    return 1;
}
