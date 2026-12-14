/**
 * Minimal microservice composition: a frontend service that calls a backend
 * service before answering its own client.
 *
 *   client --"quad"--> frontend --"double"--> backend
 *                          |
 *           4n  <----------+  (2 * (2n))
 *
 * Both services and both clients share one event loop, which is the point:
 * a handler can make an RPC of its own, and the answer arrives while the
 * outer call is still being served. The blocking await runs the loop inline;
 * the nested uv_run is what lets the backend reply reach this stack frame.
 *
 * Deliberately tiny: int32 payloads, no FlatBuffers, no threads, no files.
 */

#include "../include/uvrpc.h"
#include "../include/uvrpc_async.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FRONTEND_ADDR "tcp://127.0.0.1:5581"
#define BACKEND_ADDR  "tcp://127.0.0.1:5582"
#define FORWARD_TIMEOUT_MS 1000

typedef struct {
    uv_loop_t* loop;
    uvrpc_client_t* backend;  /* the frontend's own client to the backend */
} gateway_t;

static int32_t read_i32(const uvrpc_request_t* req, int* ok) {
    int32_t value = 0;
    *ok = req->params && req->params_size >= sizeof(value);
    if (*ok) memcpy(&value, req->params, sizeof(value));
    return value;
}

/* Backend: n -> 2n */
static void double_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    int ok;
    int32_t n = read_i32(req, &ok);
    if (!ok) {
        uvrpc_request_send_response(req, UVRPC_ERROR_INVALID_PARAM, NULL, 0);
        uvrpc_request_free(req);
        return;
    }
    int32_t out = n * 2;
    uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)&out, sizeof(out));
    uvrpc_request_free(req);
}

/* Frontend: forwards to the backend, then answers with 2 * (2n). */
static void quad_handler(uvrpc_request_t* req, void* ctx) {
    gateway_t* gw = (gateway_t*)ctx;
    int ok;
    int32_t n = read_i32(req, &ok);
    if (!ok) {
        uvrpc_request_send_response(req, UVRPC_ERROR_INVALID_PARAM, NULL, 0);
        uvrpc_request_free(req);
        return;
    }

    int32_t doubled = 0;
    int status = UVRPC_ERROR;

    uvrpc_async_ctx_t* actx = uvrpc_async_ctx_new(gw->loop);
    if (actx && uvrpc_async_exec(actx, FORWARD_TIMEOUT_MS) == UVRPC_OK) {
        uvrpc_async_result_t* result = NULL;
        int rc = uvrpc_client_call_async(actx, gw->backend, "double",
                                         (const uint8_t*)&n, sizeof(n), &result);
        if (rc == UVRPC_OK && result && result->result_size == sizeof(doubled)) {
            memcpy(&doubled, result->result, sizeof(doubled));
            status = UVRPC_OK;
        }
        if (result) uvrpc_async_result_free(result);
    }
    if (actx) uvrpc_async_ctx_free(actx);

    if (status == UVRPC_OK) {
        int32_t out = doubled * 2;
        printf("frontend: quad(%d) forwarded -> double(%d) = %d -> reply %d\n",
               n, n, doubled, out);
        fflush(stdout);
        uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)&out, sizeof(out));
    } else {
        uvrpc_request_send_response(req, UVRPC_ERROR_TRANSPORT, NULL, 0);
    }
    uvrpc_request_free(req);
}

static uvrpc_server_t* start_service(uv_loop_t* loop, const char* address,
                                    const char* method, uvrpc_handler_t handler,
                                    void* ctx) {
    uvrpc_config_t* config = uvrpc_config_new();
    uvrpc_config_set_loop(config, loop);
    uvrpc_config_set_address(config, address);
    uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);
    uvrpc_server_t* server = uvrpc_server_create(config);
    uvrpc_config_free(config);
    if (!server) return NULL;
    if (uvrpc_server_register(server, method, handler, ctx) != UVRPC_OK) {
        uvrpc_server_free(server);
        return NULL;
    }
    if (uvrpc_server_start(server) != UVRPC_OK) {
        uvrpc_server_free(server);
        return NULL;
    }
    return server;
}

static uvrpc_client_t* dial(uv_loop_t* loop, const char* address) {
    uvrpc_config_t* config = uvrpc_config_new();
    uvrpc_config_set_loop(config, loop);
    uvrpc_config_set_address(config, address);
    uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);
    uvrpc_client_t* client = uvrpc_client_create(config);
    uvrpc_config_free(config);
    if (client) uvrpc_client_connect(client);
    return client;
}

static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(5000);
    }
}

static int g_replied;
static int32_t g_answer;
static int g_answer_status;
static void on_answer(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    g_replied = 1;
    g_answer_status = resp->status;
    if (resp->result && resp->result_size == sizeof(g_answer)) {
        memcpy(&g_answer, resp->result, sizeof(g_answer));
    }
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    gateway_t gateway = { .loop = &loop, .backend = NULL };

    uvrpc_server_t* backend = start_service(&loop, BACKEND_ADDR, "double",
                                           double_handler, NULL);
    if (!backend) {
        printf("failed to start the backend service\n");
        return 1;
    }

    /* The frontend's client to the backend must exist before the frontend can
     * serve anything. */
    gateway.backend = dial(&loop, BACKEND_ADDR);
    if (!gateway.backend) {
        printf("failed to dial the backend\n");
        return 1;
    }

    uvrpc_server_t* frontend = start_service(&loop, FRONTEND_ADDR, "quad",
                                            quad_handler, &gateway);
    if (!frontend) {
        printf("failed to start the frontend service\n");
        return 1;
    }

    uvrpc_client_t* client = dial(&loop, FRONTEND_ADDR);
    if (!client) {
        printf("failed to dial the frontend\n");
        return 1;
    }

    /* Let all four connections settle. */
    pump(&loop, 60);

    int32_t n = 10;
    int rc = uvrpc_client_call(client, "quad", (const uint8_t*)&n, sizeof(n),
                              on_answer, NULL);
    printf("client: quad(%d) call rc=%d\n", n, rc);
    for (int i = 0; i < 200 && !g_replied; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(5000);
    }

    int ok = g_replied && g_answer_status == UVRPC_OK && g_answer == 40;
    printf("gateway: quad(%d) -> %d (expected 40) %s\n", n, g_answer,
           ok ? "OK" : "FAILED");

    uvrpc_client_free(client);
    uvrpc_server_stop(frontend);
    uvrpc_server_free(frontend);
    uvrpc_client_free(gateway.backend);
    uvrpc_server_stop(backend);
    uvrpc_server_free(backend);
    pump(&loop, 20);
    uv_loop_close(&loop);

    return ok ? 0 : 1;
}
