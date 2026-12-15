/*
 * Negative tests for the wire-layer defects found in the 2026-11-27 review.
 *
 * Several cases are invisible in a plain mimalloc build (a double free of a
 * still-mapped block, an out-of-bounds read of four bytes). The CI ASan job
 * builds every test with the system allocator and -fsanitize=address, which is
 * where those cases turn into failures. The remaining cases assert observable
 * return codes or delivered frames in a plain build.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <uv.h>

#include "uvrpc.h"
#include "uvbus.h"
#include "free_port.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        if (uv_run(loop, UV_RUN_NOWAIT) == 0) break;
    }
}

static int listen_raw(int* port_out) {
    int port = acceptance_free_port();
    if (port <= 0) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(fd, (struct sockaddr*)&sa, sizeof(sa)) != 0 || listen(fd, 1) != 0) {
        close(fd);
        return -1;
    }
    *port_out = port;
    return fd;
}

/* 1. A malformed frame arriving at a client used to be freed twice: four early
 * returns in client_recv_callback() freed the transport's frame_copy, which the
 * transport freed again after the callback returned. */
static void test_client_double_free(void) {
    printf("[1] malformed frame at client\n");
    int port;
    int lfd = listen_raw(&port);
    check(lfd >= 0, "raw listener");
    if (lfd < 0) return;

    uv_loop_t loop;
    uv_loop_init(&loop);
    char addr[64];
    snprintf(addr, sizeof(addr), "tcp://127.0.0.1:%d", port);
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, addr);
    uvrpc_config_set_transport(cfg, UVBUS_TRANSPORT_TCP);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(client != NULL, "client created");
    if (!client) { close(lfd); uv_loop_close(&loop); return; }
    uvrpc_client_connect(client);
    pump(&loop, 40);

    int cfd = accept(lfd, NULL, NULL);
    check(cfd >= 0, "peer accepted");
    if (cfd >= 0) {
        uint8_t frame[12] = {0,0,0,8, 0,0,0,0, 0,0,0,0};
        (void)write(cfd, frame, sizeof(frame));
        close(cfd);
        pump(&loop, 40);
    }
    /* Old code aborted here; new code leaves the client usable. */
    check(uvrpc_client_call(client, "x", NULL, 0, NULL, NULL) != UVRPC_OK,
          "client still alive after malformed frame");
    uvrpc_client_free(client);
    pump(&loop, 10);
    uv_loop_close(&loop);
    close(lfd);
}

/* 2. The refusal path read a FlatBuffers root before checking the buffer. A
 * one-byte frame made valgrind report an invalid read of size 2. */
static void test_server_refusal_oob(void) {
    printf("[2] short frame on refusal path\n");
    int port = acceptance_free_port();
    check(port > 0, "free port");
    if (port <= 0) return;

    uv_loop_t loop;
    uv_loop_init(&loop);
    char addr[64];
    snprintf(addr, sizeof(addr), "tcp://127.0.0.1:%d", port);
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, addr);
    uvrpc_config_set_transport(cfg, UVBUS_TRANSPORT_TCP);
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL, "server created");
    if (!server) { uv_loop_close(&loop); return; }
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    uvrpc_server_stop(server);
    pump(&loop, 20);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (connect(fd, (struct sockaddr*)&sa, sizeof(sa)) == 0) {
        uint8_t frame[5] = {0,0,0,1,0};
        (void)write(fd, frame, sizeof(frame));
        pump(&loop, 20);
    }
    close(fd);
    uvrpc_server_free(server);
    pump(&loop, 10);
    uv_loop_close(&loop);
}

/* 3. The server branch of tcp_send()/ipc_send() copied the frame template into
 * each client's write buffer but never freed the template. Plain runs show no
 * symptom; the CI ASan job reports the leaked blocks at exit. */
static void test_server_send_no_leak(void) {
    printf("[3] server send template released\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    int port = acceptance_free_port();
    char addr[64];
    snprintf(addr, sizeof(addr), "tcp://127.0.0.1:%d", port);

    uvbus_config_t* cfg = uvbus_config_new();
    uvbus_config_set_loop(cfg, &loop);
    uvbus_config_set_transport(cfg, UVBUS_TRANSPORT_TCP);
    uvbus_config_set_address(cfg, addr);
    uvbus_t* bus = uvbus_server_new(cfg);
    uvbus_config_free(cfg);
    check(bus && uvbus_listen(bus) == UVBUS_OK, "bus server listening");
    if (!bus) { uv_loop_close(&loop); return; }
    bus->is_active = 1;
    pump(&loop, 20);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (connect(fd, (struct sockaddr*)&sa, sizeof(sa)) == 0) {
        pump(&loop, 20);
        uint8_t payload[8] = {1,2,3,4,5,6,7,8};
        for (int i = 0; i < 20; i++) {
            check(uvbus_send(bus, payload, sizeof(payload)) == UVBUS_OK,
                  "server send succeeded");
        }
        pump(&loop, 20);
    }
    close(fd);
    uvbus_free(bus);
    pump(&loop, 20);
    uv_loop_close(&loop);
}

/* 4. The fourth public send entry skipped the payload guard. */
static void test_client_send_guard(void) {
    printf("[4] client_send NULL payload\n");
    int port;
    int lfd = listen_raw(&port);
    check(lfd >= 0, "raw listener");
    if (lfd < 0) return;

    uv_loop_t loop;
    uv_loop_init(&loop);
    char addr[64];
    snprintf(addr, sizeof(addr), "tcp://127.0.0.1:%d", port);
    uvbus_config_t* cfg = uvbus_config_new();
    uvbus_config_set_loop(cfg, &loop);
    uvbus_config_set_transport(cfg, UVBUS_TRANSPORT_TCP);
    uvbus_config_set_address(cfg, addr);
    uvbus_t* bus = uvbus_client_new(cfg);
    uvbus_config_free(cfg);
    uvbus_connect(bus);
    pump(&loop, 40);
    int cfd = accept(lfd, NULL, NULL);
    if (cfd >= 0) {
        pump(&loop, 10);
        check(uvbus_client_send(bus, NULL, 8) == UVBUS_ERROR_INVALID_PARAM,
              "NULL payload rejected at the fourth entry");
        close(cfd);
    }
    uvbus_free(bus);
    pump(&loop, 10);
    uv_loop_close(&loop);
    close(lfd);
}

/* 5. SAMELOOP's hot path called a cached recv callback with no NULL check. */
static void test_sameloop_null_callback(void) {
    printf("[5] sameloop server without recv callback\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* reg = uvbus_loop_registry_new();

    uvbus_config_t* scfg = uvbus_config_new();
    uvbus_config_set_loop_registry(scfg, reg);
    uvbus_config_set_loop(scfg, &loop);
    uvbus_config_set_transport(scfg, UVBUS_TRANSPORT_SAMELOOP);
    uvbus_config_set_address(scfg, "sameloop://review");
    uvbus_t* server = uvbus_server_new(scfg);
    uvbus_config_free(scfg);
    check(server && uvbus_listen(server) == UVBUS_OK, "sameloop server");
    if (!server) { uvbus_loop_registry_free(reg); uv_loop_close(&loop); return; }

    uvbus_config_t* ccfg = uvbus_config_new();
    uvbus_config_set_loop_registry(ccfg, reg);
    uvbus_config_set_loop(ccfg, &loop);
    uvbus_config_set_transport(ccfg, UVBUS_TRANSPORT_SAMELOOP);
    uvbus_config_set_address(ccfg, "sameloop://review");
    uvbus_t* client = uvbus_client_new(ccfg);
    uvbus_config_free(ccfg);
    uvbus_connect(client);
    uint8_t data[4] = {1,2,3,4};
    check(uvbus_send(client, data, sizeof(data)) == UVBUS_OK,
          "send survives a server with no recv callback");
    uvbus_free(client);
    uvbus_free(server);
    pump(&loop, 10);
    uvbus_loop_registry_free(reg);
    uv_loop_close(&loop);
}

/* 6. A 64 KB payload plus its 4-byte prefix filled the old 64 KB IPC read
 * buffer exactly; the remaining bytes overflowed and were silently dropped. */
static int ipc_frames;
static void ipc_recv(const uint8_t* data, size_t size, void* ctx, void* ctx2) {
    (void)data; (void)size; (void)ctx; (void)ctx2;
    ipc_frames++;
}

static void test_ipc_large_frame(void) {
    printf("[6] IPC frame at the size cap\n");
    char path[128];
    snprintf(path, sizeof(path), "ipc:///tmp/uvrpc-review-%d.sock", (int)getpid());
    unlink(path + 6);

    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_config_t* scfg = uvbus_config_new();
    uvbus_config_set_loop(scfg, &loop);
    uvbus_config_set_transport(scfg, UVBUS_TRANSPORT_IPC);
    uvbus_config_set_address(scfg, path);
    uvbus_config_set_recv_callback(scfg, ipc_recv, NULL);
    uvbus_t* server = uvbus_server_new(scfg);
    uvbus_config_free(scfg);
    check(server && uvbus_listen(server) == UVBUS_OK, "IPC server");
    if (!server) { uv_loop_close(&loop); return; }
    server->is_active = 1;
    pump(&loop, 20);

    uvbus_config_t* ccfg = uvbus_config_new();
    uvbus_config_set_loop(ccfg, &loop);
    uvbus_config_set_transport(ccfg, UVBUS_TRANSPORT_IPC);
    uvbus_config_set_address(ccfg, path);
    uvbus_t* client = uvbus_client_new(ccfg);
    uvbus_config_free(ccfg);
    uvbus_connect(client);
    pump(&loop, 40);

    uint8_t* big = (uint8_t*)malloc(65536);
    check(big != NULL, "large payload allocated");
    if (big) {
        memset(big, 0x5a, 65536);
        ipc_frames = 0;
        check(uvbus_send(client, big, 65536) == UVBUS_OK, "large frame sent");
        for (int i = 0; i < 200 && ipc_frames == 0; i++) uv_run(&loop, UV_RUN_NOWAIT);
        check(ipc_frames == 1, "large frame delivered");
        free(big);
    }
    uvbus_free(client);
    uvbus_free(server);
    pump(&loop, 20);
    uv_loop_close(&loop);
    unlink(path + 6);
}

/* 7. uvrpc_response_send_stream() used to encode every chunk as type=1, so
 * the client released the callback slot after the first chunk. */
static int stream_chunks;
static int stream_more_seen;
static int stream_end_seen;
static void stream_response_cb(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    if (resp && resp->result_size > 0) stream_chunks++;
    /* The two predicates are the clients only way to tell a chunk from the
     * last one; if they collapse, a caller either stops early or waits for a
     * response that will never come. */
    if (uvrpc_response_is_stream_more(resp)) stream_more_seen++;
    if (uvrpc_response_is_stream_end(resp)) stream_end_seen++;
}

static void stream_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    const uint8_t a[1] = {'a'};
    const uint8_t b[1] = {'b'};
    check(uvrpc_response_send_stream(req, a, 1, 0) == UVRPC_OK, "stream chunk 1");
    check(uvrpc_response_send_stream(req, b, 1, 1) == UVRPC_OK, "stream chunk 2");
    uvrpc_request_free(req);
}

static void test_stream_chunks(void) {
    printf("[7] two stream chunks\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    int port = acceptance_free_port();
    char addr[64];
    snprintf(addr, sizeof(addr), "tcp://127.0.0.1:%d", port);

    uvrpc_config_t* scfg = uvrpc_config_new();
    uvrpc_config_set_loop(scfg, &loop);
    uvrpc_config_set_address(scfg, addr);
    uvrpc_config_set_transport(scfg, UVBUS_TRANSPORT_TCP);
    uvrpc_server_t* server = uvrpc_server_create(scfg);
    uvrpc_config_free(scfg);
    uvrpc_server_register(server, "stream", stream_handler, NULL);
    uvrpc_server_start(server);
    pump(&loop, 10);

    uvrpc_config_t* ccfg = uvrpc_config_new();
    uvrpc_config_set_loop(ccfg, &loop);
    uvrpc_config_set_address(ccfg, addr);
    uvrpc_config_set_transport(ccfg, UVBUS_TRANSPORT_TCP);
    uvrpc_client_t* client = uvrpc_client_create(ccfg);
    uvrpc_config_free(ccfg);
    uvrpc_client_connect(client);
    pump(&loop, 30);

    stream_chunks = 0;
    stream_more_seen = 0;
    stream_end_seen = 0;
    check(uvrpc_client_call(client, "stream", NULL, 0,
                            stream_response_cb, NULL) == UVRPC_OK, "stream call");
    for (int i = 0; i < 200 && stream_chunks < 2; i++) uv_run(&loop, UV_RUN_NOWAIT);
    check(stream_chunks == 2, "both stream chunks delivered");
    check(stream_more_seen == 1, "the intermediate chunk is reported as more");
    check(stream_end_seen == 1, "the final chunk is reported as the end");

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    pump(&loop, 10);
    uv_loop_close(&loop);
}

/* 8. The registry free path ignored refcount and freed the object under a
 * transport that still held a reference. */
static void test_registry_refcount(void) {
    printf("[8] registry freed before its transport\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* reg = uvbus_loop_registry_new();
    uvbus_config_t* cfg = uvbus_config_new();
    uvbus_config_set_loop_registry(cfg, reg);
    uvbus_config_set_loop(cfg, &loop);
    uvbus_config_set_transport(cfg, UVBUS_TRANSPORT_INPROC);
    uvbus_config_set_address(cfg, "inproc://review-early-free");
    uvbus_t* server = uvbus_server_new(cfg);
    uvbus_config_free(cfg);
    check(server && uvbus_listen(server) == UVBUS_OK, "inproc server");
    if (!server) { uvbus_loop_registry_free(reg); uv_loop_close(&loop); return; }
    /* Drop the caller's reference while the transport still holds one. */
    uvbus_loop_registry_free(reg);
    pump(&loop, 10);
    uvbus_free(server);
    pump(&loop, 10);
    uv_loop_close(&loop);
}

int main(void) {
    test_client_double_free();
    test_server_refusal_oob();
    test_server_send_no_leak();
    test_client_send_guard();
    test_sameloop_null_callback();
    test_ipc_large_frame();
    test_stream_chunks();
    test_registry_refcount();

    if (failures == 0) {
        printf("review wire regressions: OK\n");
        return 0;
    }
    printf("review wire regressions: %d failure(s)\n", failures);
    return 1;
}
