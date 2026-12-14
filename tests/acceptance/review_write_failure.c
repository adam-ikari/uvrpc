/*
 * Negative tests for the synchronous write-failure branches of the socket
 * transports. They cannot be reached from a normal run: uv_write only fails
 * synchronously when libuv refuses the request outright (no memory for its
 * internal queue, or a closed handle), and nothing in the test suite ever
 * provokes that. Link-time wrapping lets one chosen uv_write fail, so the
 * rollback path is exercised instead of assumed.
 *
 * What is asserted:
 *   - client send reports UVBUS_ERROR_IO, or UVBUS_ERROR_BUFFER_FULL for
 *     UV_ENOBUFS (the two codes the driver maps);
 *   - server send stays best-effort: it returns OK but must free the frame
 *     and the write request for the peer it could not reach. That half is
 *     only observable under ASan, which is where the CI sanitizer job runs
 *     this file.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "uvbus.h"
#include "uvrpc.h"
#include "free_port.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* Armed to fail the next write with the given libuv error, once. */
static int fail_next_uv_write;
static int fail_next_uv_udp_send;

int __real_uv_write(uv_write_t* req, uv_stream_t* handle, const uv_buf_t bufs[],
                    unsigned int nbufs, uv_write_cb cb);

int __wrap_uv_write(uv_write_t* req, uv_stream_t* handle, const uv_buf_t bufs[],
                    unsigned int nbufs, uv_write_cb cb) {
    if (fail_next_uv_write != 0) {
        int err = fail_next_uv_write;
        fail_next_uv_write = 0;
        return err;
    }
    return __real_uv_write(req, handle, bufs, nbufs, cb);
}

int __real_uv_udp_send(uv_udp_send_t* req, uv_udp_t* handle, const uv_buf_t bufs[],
                      unsigned int nbufs, const struct sockaddr* addr,
                      uv_udp_send_cb cb);

int __wrap_uv_udp_send(uv_udp_send_t* req, uv_udp_t* handle, const uv_buf_t bufs[],
                      unsigned int nbufs, const struct sockaddr* addr,
                      uv_udp_send_cb cb) {
    if (fail_next_uv_udp_send != 0) {
        int err = fail_next_uv_udp_send;
        fail_next_uv_udp_send = 0;
        return err;
    }
    return __real_uv_udp_send(req, handle, bufs, nbufs, addr, cb);
}

static void noop_recv(const uint8_t* data, size_t size, void* client_ctx,
                      void* server_ctx) {
    (void)data; (void)size; (void)client_ctx; (void)server_ctx;
}

static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(1000);
    }
}

static void run_case(uvbus_transport_type_t type, const char* address, int is_udp) {
    printf("transport %d\n", (int)type);
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_config_t* scfg = uvbus_config_new();
    uvbus_config_set_loop(scfg, &loop);
    uvbus_config_set_transport(scfg, type);
    uvbus_config_set_address(scfg, address);
    uvbus_config_set_recv_callback(scfg, noop_recv, NULL);
    uvbus_t* server = uvbus_server_new(scfg);
    uvbus_config_free(scfg);
    check(server != NULL, "server bus created");
    if (!server) { uv_loop_close(&loop); return; }
    check(uvbus_listen(server) == UVBUS_OK, "server listens");
    pump(&loop, 20);

    uvbus_config_t* ccfg = uvbus_config_new();
    uvbus_config_set_loop(ccfg, &loop);
    uvbus_config_set_transport(ccfg, type);
    uvbus_config_set_address(ccfg, address);
    uvbus_config_set_recv_callback(ccfg, noop_recv, NULL);
    uvbus_t* client = uvbus_client_new(ccfg);
    uvbus_config_free(ccfg);
    check(client != NULL, "client bus created");
    if (client) {
        check(uvbus_connect(client) == UVBUS_OK, "client connect started");
        for (int i = 0; i < 100 && !uvbus_is_connected(client); i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }
        check(uvbus_is_connected(client), "client connected");

        uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        int* fail_hook = is_udp ? &fail_next_uv_udp_send : &fail_next_uv_write;

        *fail_hook = UV_EINVAL;
        check(uvbus_send(client, payload, sizeof(payload)) == UVBUS_ERROR_IO,
              "client send reports IO on a refused write");
        check(*fail_hook == 0, "the injected failure was consumed");

        *fail_hook = UV_ENOBUFS;
        check(uvbus_send(client, payload, sizeof(payload)) == UVBUS_ERROR_BUFFER_FULL,
              "client send reports BUFFER_FULL on UV_ENOBUFS");

        /* Server send is best-effort by contract: a peer it cannot write to
         * is skipped and the call still succeeds. The freed frame/request
         * are what ASan checks here. UDP's server send needs a target, so it
         * is not exercised here. */
        if (!is_udp) {
            fail_next_uv_write = UV_EINVAL;
            check(uvbus_send(server, payload, sizeof(payload)) == UVBUS_OK,
                  "server send stays best-effort");
        }

        uvbus_free(client);
    }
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
    run_case(UVBUS_TRANSPORT_TCP, tcp_address, 0);

    char ipc_path[128];
    snprintf(ipc_path, sizeof(ipc_path), "/tmp/uvrpc-wf-%d.sock", (int)getpid());
    char ipc_address[160];
    snprintf(ipc_address, sizeof(ipc_address), "ipc://%s", ipc_path);
    unlink(ipc_path);
    run_case(UVBUS_TRANSPORT_IPC, ipc_address, 0);
    unlink(ipc_path);

    int udp_port = acceptance_free_port();
    if (udp_port > 0) {
        char udp_address[64];
        snprintf(udp_address, sizeof(udp_address), "udp://127.0.0.1:%d", udp_port);
        run_case(UVBUS_TRANSPORT_UDP, udp_address, 1);
    }

    if (failures == 0) {
        printf("review write failure: OK\n");
        return 0;
    }
    printf("review write failure: %d failure(s)\n", failures);
    return 1;
}
