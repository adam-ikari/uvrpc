/*
 * Fault-injection negative tests for the three allocation-failure paths the
 * normal suite cannot reach. Link-time --wrap redirects the library's calls
 * to these wrappers; each wrapper fails exactly one chosen allocation and then
 * lets every later one through, so the test observes the error path in
 * isolation. The old code either crashed or left accounting inconsistent.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "uvrpc.h"
#include "uvrpc_allocator.h"
#include "uvrpc_async.h"
#include "uvrpc_primitives.h"
#include "uvrpc_flatbuffers.h"
#include "uvrpc_msgid.h"
#include "uvbus.h"
#include "uvbus_config.h"
#include "free_port.h"
#include "uvasync.h"
#include <flatcc/flatcc_builder.h>

static int failures;
static int fail_finalize;
static int fail_strdup;
/* The same string can be duplicated more than once on the way to the code
 * under test (the decoder's method copy, then the server's lowercase one);
 * skip that many matching calls before failing. */
static int fail_strdup_skip;
static int fail_promise_alloc;
static int fail_msgid_ctx;
static int fail_bus_config;
/* One-shot: fail the next uvrpc_alloc() of exactly this size. */
static size_t fail_alloc_size;
/* One-shot: fail the next uvrpc_alloc() of at least this size. Used when the
 * exact size is not known up front (a frame copy's size depends on the
 * encoded request), but everything smaller in the window is known not to be
 * the target. */
static size_t fail_alloc_min_size;
/* Skip this many matching allocations first (the same payload is copied more
 * than once on the way to an async result). */
static int fail_alloc_skip;
/* One-shot: fail the next uvrpc_realloc() of exactly this size. */
static size_t fail_realloc_size;

void* __real_uvrpc_alloc(size_t size);
void* __real_uvrpc_realloc(void* ptr, size_t size);
char* __real_uvrpc_strdup(const char* s);
void* __real_flatcc_builder_finalize_buffer(flatcc_builder_t* B, size_t* size_out);
uvrpc_msgid_ctx_t* __real_uvrpc_msgid_ctx_new(void);
uvbus_config_t* __real_uvbus_config_new(void);

uvrpc_msgid_ctx_t* __wrap_uvrpc_msgid_ctx_new(void) {
    if (fail_msgid_ctx) {
        fail_msgid_ctx = 0;
        return NULL;
    }
    return __real_uvrpc_msgid_ctx_new();
}

uvbus_config_t* __wrap_uvbus_config_new(void) {
    if (fail_bus_config) {
        fail_bus_config = 0;
        return NULL;
    }
    return __real_uvbus_config_new();
}

void* __wrap_uvrpc_alloc(size_t size) {
    /* libuv's read alloc callback asks for exactly 64 KB on every read event.
     * It is not the target of the frame-copy case, and it runs before the
     * frames in the same callback, so let it through. */
    if (fail_alloc_min_size != 0 && size >= fail_alloc_min_size && size != 65536) {
        fail_alloc_min_size = 0;
        return NULL;
    }
    if (fail_alloc_size != 0 && size == fail_alloc_size) {
        if (fail_alloc_skip > 0) {
            fail_alloc_skip--;
        } else {
            fail_alloc_size = 0;
            return NULL;
        }
    }
    if (fail_promise_alloc && size == sizeof(uvrpc_promise_t)) {
        fail_promise_alloc = 0;
        return NULL;
    }
    return __real_uvrpc_alloc(size);
}

void* __wrap_uvrpc_realloc(void* ptr, size_t size) {
    if (fail_realloc_size != 0 && size == fail_realloc_size) {
        fail_realloc_size = 0;
        return NULL;
    }
    return __real_uvrpc_realloc(ptr, size);
}

char* __wrap_uvrpc_strdup(const char* s) {
    if (fail_strdup) {
        if (fail_strdup_skip > 0) {
            fail_strdup_skip--;
        } else {
            fail_strdup = 0;
            return NULL;
        }
    }
    return __real_uvrpc_strdup(s);
}

void* __wrap_flatcc_builder_finalize_buffer(flatcc_builder_t* B, size_t* size_out) {
    if (fail_finalize) {
        fail_finalize = 0;
        return NULL;
    }
    return __real_flatcc_builder_finalize_buffer(B, size_out);
}

/* The combinators' deadline is a timer; failing its init is the one way to
 * reach the "could not arm the deadline" branch. */
static int fail_timer_init;
int __real_uv_timer_init(uv_loop_t* loop, uv_timer_t* handle);
int __wrap_uv_timer_init(uv_loop_t* loop, uv_timer_t* handle) {
    if (fail_timer_init) {
        fail_timer_init = 0;
        return UV_EINVAL;
    }
    return __real_uv_timer_init(loop, handle);
}

static void check(int ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* The encoders used to leave *out_data untouched and still return UVRPC_OK
 * when flatcc could not produce a buffer. */
static void test_encoder_finalize_failure(void) {
    printf("[OOM1] encoder finalize failure\n");
    uint8_t* out = (uint8_t*)0x1;
    size_t size = 123;

    fail_finalize = 1;
    check(uvrpc_encode_request(1, "x", NULL, 0, &out, &size) != UVRPC_OK,
          "request encoder reports failure");
    check(out == NULL && size == 0, "request encoder clears its outputs");

    out = (uint8_t*)0x1;
    size = 123;
    fail_finalize = 1;
    check(uvrpc_encode_response(1, (const uint8_t*)"v", 1, &out, &size) != UVRPC_OK,
          "response encoder reports failure");
    check(out == NULL && size == 0, "response encoder clears its outputs");

    out = (uint8_t*)0x1;
    size = 123;
    fail_finalize = 1;
    check(uvrpc_encode_response_more(1, (const uint8_t*)"v", 1, &out, &size) != UVRPC_OK,
          "response_more encoder reports failure");
    check(out == NULL && size == 0, "response_more encoder clears its outputs");
}

/* INPROC listen copied the endpoint name without checking allocation failure,
 * then hashed NULL. */
static void test_inproc_strdup_failure(void) {
    printf("[OOM2] inproc endpoint name allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* reg = uvbus_loop_registry_new();

    uvbus_config_t* cfg = uvbus_config_new();
    uvbus_config_set_loop_registry(cfg, reg);
    uvbus_config_set_loop(cfg, &loop);
    uvbus_config_set_transport(cfg, UVBUS_TRANSPORT_INPROC);
    uvbus_config_set_address(cfg, "inproc://oom-name");
    uvbus_t* server = uvbus_server_new(cfg);
    uvbus_config_free(cfg);
    check(server != NULL, "bus created");
    if (!server) { uvbus_loop_registry_free(reg); uv_loop_close(&loop); return; }

    fail_strdup = 1;
    uvbus_error_t err = uvbus_listen(server);
    check(err == UVBUS_ERROR_NO_MEMORY, "listen reports the allocation failure");
    check(fail_strdup == 0, "the injected failure was consumed");

    uvbus_free(server);
    for (int i = 0; i < 20; i++) {
        if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break;
    }
    uvbus_loop_registry_free(reg);
    uv_loop_close(&loop);
}

/* decode_request returned OK with *out_method = NULL when the method copy
 * could not be allocated; the server then answered METHOD_NOT_FOUND for a
 * request whose method was perfectly well there. An allocation failure is
 * not "no method". */
static void test_decode_request_method_alloc_failure(void) {
    printf("[OOM4] decode request method allocation failure\n");
    uint8_t* frame = NULL;
    size_t frame_size = 0;
    check(uvrpc_encode_request(1, "m", NULL, 0, &frame, &frame_size) == UVRPC_OK,
          "frame encoded");

    uint32_t msgid = 0;
    char* method = (char*)0x1;
    const uint8_t* params = NULL;
    size_t params_size = 0;

    fail_strdup = 1;
    int rc = uvrpc_decode_request(frame, frame_size, &msgid, &method,
                                  &params, &params_size);
    check(fail_strdup == 0, "the injected failure was consumed");
    check(rc == UVRPC_ERROR_NO_MEMORY,
          "decode reports the allocation failure instead of OK");
    check(method == NULL, "no half-written method is returned");

    uvrpc_free_encoded(frame);
}

/* The message id generator is created before the bus. A NULL there used to be
 * carried along: msgid 0 is the reserved "no id" value, so every request got 0
 * and the second one collided with the first in the routing ring. A client
 * that cannot route requests is not a client -- report the failure. */
static void test_client_create_msgid_alloc_failure(void) {
    printf("[OOM5] client create msgid context allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, "inproc://oom-msgid");

    fail_msgid_ctx = 1;
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    check(fail_msgid_ctx == 0, "the injected failure was consumed");
    check(client == NULL, "client create reports the allocation failure");
    if (client) {
        uvrpc_client_free(client);
    }

    uvrpc_config_free(cfg);
    uv_loop_close(&loop);
}

/* The bus config is created after the client's own allocations. The old
 * cleanup freed the address and the client but not the pending-callback ring,
 * so this path leaked. The leak is only visible under valgrind, which is why
 * this test also has a memcheck entry. */
static void test_client_create_bus_config_alloc_failure(void) {
    printf("[OOM6] client create bus config allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, "inproc://oom-buscfg");

    fail_bus_config = 1;
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    check(fail_bus_config == 0, "the injected failure was consumed");
    check(client == NULL, "client create reports the allocation failure");
    if (client) {
        uvrpc_client_free(client);
    }

    uvrpc_config_free(cfg);
    uv_loop_close(&loop);
}

static void noop_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    (void)promise;
}

/* The client copies a response's result for the duration of the callback. When
 * that copy could not be allocated the callback still ran -- with result NULL
 * and result_size set to the frame's size. A caller that trusts the size
 * dereferences NULL; one that does not silently loses the answer. The size and
 * the buffer must agree, and the failure must be named. */
#define OOM_RESULT_SIZE 777

static void big_result_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    uint8_t payload[OOM_RESULT_SIZE];
    memset(payload, 0x5a, sizeof(payload));
    uvrpc_request_send_response(req, UVRPC_OK, payload, sizeof(payload));
}

static int response_seen;
static int response_status;
static size_t response_result_size;
static const uint8_t* response_result;

static void big_result_callback(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    response_seen = 1;
    response_status = resp->status;
    response_result_size = resp->result_size;
    response_result = resp->result;
}

static void test_client_response_copy_alloc_failure(void) {
    printf("[OOM7] client response copy allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://oom-response");
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "big", big_result_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    response_seen = 0;
    response_status = 12345;
    response_result_size = 12345;
    response_result = (const uint8_t*)0x1;

    /* INPROC delivers synchronously, so the copy inside the response callback
     * is the next allocation of exactly this size. */
    fail_alloc_size = OOM_RESULT_SIZE;
    int rc = uvrpc_client_call(client, "big", NULL, 0, big_result_callback, NULL);
    check(fail_alloc_size == 0, "the injected failure was consumed");
    check(rc == UVRPC_OK, "the call itself was accepted");
    check(response_seen, "the callback ran");
    check(response_result == NULL, "no result buffer is handed out");
    check(response_result_size == 0, "no result size is claimed without a buffer");
    check(response_status == UVRPC_ERROR_NO_MEMORY,
          "the allocation failure is reported as such");

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uvbus_loop_registry_free(registry);
    uv_loop_close(&loop);
}

/* submit() counted the task into the waitgroup before allocating; a failed
 * allocation left both counters elevated and wait_all() could never succeed. */
static void test_submit_accounting_rollback(void) {
    printf("[OOM3] submit allocation failure accounting\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 2);
    check(sched != NULL, "scheduler created");
    if (!sched) { uvasync_context_destroy(ctx); uv_loop_close(&loop); return; }

    uvrpc_promise_t* promise = uvrpc_promise_create(&loop);
    fail_promise_alloc = 1;
    int rc = uvasync_submit(sched, noop_task, NULL, promise);
    check(rc == UVASYNC_ERROR_NO_MEMORY, "submit reports the allocation failure");
    check(sched->submitted_tasks == 0, "submitted count not left elevated");
    check(sched->waitgroup.count == 0, "waitgroup count not left elevated");

    uvrpc_promise_destroy(promise);
    uvasync_scheduler_destroy(sched);
    for (int i = 0; i < 40; i++) uv_run(&loop, UV_RUN_NOWAIT);
    uvasync_context_destroy(ctx);
    for (int i = 0; i < 20; i++) {
        if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break;
    }
    uv_loop_close(&loop);
}

/* The async path copies the response payload too. A failed copy used to be
 * reported as a successful call carrying an empty result; it is the same
 * allocation failure the result object's own allocation already reports. */
static void test_async_response_copy_alloc_failure(void) {
    printf("[OOM8] async response copy allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://oom-async-response");
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "big", big_result_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    uvrpc_async_ctx_t* actx = uvrpc_async_ctx_new(&loop);
    check(actx != NULL, "async context created");
    if (actx) {
        check(uvrpc_async_exec(actx, 1000) == UVRPC_OK, "async block started");
        uvrpc_async_result_t* res = NULL;
        /* The response payload is copied twice on this path: once by the
         * client's response callback, once into the async result. Fail the
         * second one -- the one this test is about. */
        fail_alloc_size = OOM_RESULT_SIZE;
        fail_alloc_skip = 1;
        int rc = uvrpc_client_call_async(actx, client, "big", NULL, 0, &res);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc == UVRPC_ERROR_NO_MEMORY, "the allocation failure is reported");
        check(res == NULL, "no result is handed out");
        uvrpc_async_ctx_free(actx);
    }

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uvbus_loop_registry_free(registry);
    uv_loop_close(&loop);
}

/* A combinator waits on slots, not on the transport. When the result object
 * for a response could not be allocated, the slot was left empty and the wait
 * went on to its deadline -- or forever without one. An allocation failure has
 * to end the wait and be named. */
static void test_concurrent_result_alloc_failure(void) {
    printf("[OOM9] concurrent result allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://oom-concurrent");
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "big", big_result_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    uvrpc_async_ctx_t* actx = uvrpc_async_ctx_new(&loop);
    check(actx != NULL, "async context created");
    if (actx) {
        uvrpc_client_t* clients[1] = {client};
        const char* methods[1] = {"big"};
        const uint8_t* params[1] = {NULL};
        size_t sizes[1] = {0};
        uvrpc_async_result_t** results = NULL;

        fail_alloc_size = sizeof(uvrpc_async_result_t);
        fail_alloc_skip = 0;
        /* A deadline makes the old behaviour a TIMEOUT rather than a hang. */
        int rc = uvrpc_async_all(actx, clients, methods, params, sizes,
                                 &results, 1, 300);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc == UVRPC_ERROR_NO_MEMORY, "the allocation failure ends the wait");
        check(results == NULL, "no results array is handed out");

        uvrpc_async_ctx_free(actx);
    }

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uvbus_loop_registry_free(registry);
    uv_loop_close(&loop);
}

/* A participant answer that cannot be copied must reject the combined
 * promise. Recording size 0 instead made all() fulfil with that participant's
 * bytes silently missing -- the same "OOM is not an empty answer" rule the
 * response copy follows. */
static void test_promise_all_result_copy_failure(void) {
    printf("[OOM10] promise_all result copy allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_promise_t* participant = uvrpc_promise_create(&loop);
    uvrpc_promise_t* combined = uvrpc_promise_create(&loop);
    check(participant != NULL && combined != NULL, "promises created");
    if (participant && combined) {
        enum { PAYLOAD_SIZE = 61 };
        uint8_t value[PAYLOAD_SIZE];
        memset(value, 0xab, sizeof(value));

        check(uvrpc_promise_all(&participant, 1, combined, &loop) == UVRPC_OK,
              "all registered");
        check(uvrpc_promise_resolve(participant, value, sizeof(value)) == UVRPC_OK,
              "participant resolved");
        /* The copy inside the combinator's callback is the next allocation of
         * exactly this size (resolve's own copy has already happened). */
        fail_alloc_size = PAYLOAD_SIZE;
        for (int i = 0; i < 40 && uvrpc_promise_is_pending(combined); i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(uvrpc_promise_is_rejected(combined),
              "the combined promise is rejected, not fulfilled short");
        check(uvrpc_promise_get_error_code(combined) == UVRPC_ERROR_NO_MEMORY,
              "reported as NO_MEMORY");
    }
    if (participant) uvrpc_promise_destroy(participant);
    if (combined) uvrpc_promise_destroy(combined);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* Same rule for allSettled: the entry says "fulfilled" and carries a size, so
 * a failed copy cannot be recorded as a zero-length answer. */
static void test_promise_all_settled_result_copy_failure(void) {
    printf("[OOM11] promise_all_settled result copy allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_promise_t* participant = uvrpc_promise_create(&loop);
    uvrpc_promise_t* combined = uvrpc_promise_create(&loop);
    check(participant != NULL && combined != NULL, "promises created");
    if (participant && combined) {
        enum { PAYLOAD_SIZE = 67 };
        uint8_t value[PAYLOAD_SIZE];
        memset(value, 0xcd, sizeof(value));

        check(uvrpc_promise_all_settled(&participant, 1, combined, &loop) == UVRPC_OK,
              "allSettled registered");
        check(uvrpc_promise_resolve(participant, value, sizeof(value)) == UVRPC_OK,
              "participant resolved");
        fail_alloc_size = PAYLOAD_SIZE;
        for (int i = 0; i < 40 && uvrpc_promise_is_pending(combined); i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(uvrpc_promise_is_fulfilled(combined),
              "allSettled still reports every outcome");
        uint8_t* blob = NULL;
        size_t blob_size = 0;
        check(uvrpc_promise_get_result(combined, &blob, &blob_size) == UVRPC_OK,
              "the combined result is readable");
        int entry_count = 0;
        if (blob && blob_size >= sizeof(int) + sizeof(uint8_t) + sizeof(int32_t)) {
            memcpy(&entry_count, blob, sizeof(int));
            uint8_t status = blob[sizeof(int)];
            int32_t code = 0;
            memcpy(&code, blob + sizeof(int) + sizeof(uint8_t), sizeof(code));
            check(entry_count == 1, "one entry");
            check(status == 2, "the entry is rejected, not a fulfilled empty one");
            check(code == UVRPC_ERROR_NO_MEMORY, "the entry names NO_MEMORY");
        } else {
            check(0, "the combined result is readable");
        }
    }
    if (participant) uvrpc_promise_destroy(participant);
    if (combined) uvrpc_promise_destroy(combined);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The batch waiter copies every task's payload into the caller's array. When
 * one copy failed it returned an error but left the array (and the copies
 * already made) with the caller, which has no way to know which entries are
 * real -- the function had just told it the batch failed. */
static uint8_t batch_copy_payload[512];

static void batch_copy_task(void* data, uvrpc_promise_t* promise) {
    size_t size = (size_t)(uintptr_t)data;
    uvrpc_promise_resolve(promise, batch_copy_payload, size);
}

static void test_batch_wait_result_copy_failure(void) {
    printf("[OOM12] batch wait result copy allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* actx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(actx, 2);
    check(sched != NULL, "scheduler created");
    if (sched) {
        memset(batch_copy_payload, 0x5a, sizeof(batch_copy_payload));
        uvasync_task_t tasks[2];
        memset(tasks, 0, sizeof(tasks));
        tasks[0].fn = batch_copy_task;
        tasks[0].data = (void*)(uintptr_t)71;
        tasks[1].fn = batch_copy_task;
        tasks[1].data = (void*)(uintptr_t)73;

        uint8_t** results = (uint8_t**)0x1;
        size_t* sizes = (size_t*)0x1;
        /* The 73-byte payload is allocated twice: once by resolve() inside the
         * task, once by the batch copy. Fail the second. */
        fail_alloc_size = 73;
        fail_alloc_skip = 1;
        int rc = uvasync_submit_batch_and_wait(sched, tasks, 2, &results,
                                              &sizes, 1000);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc != UVASYNC_OK, "the copy failure is reported");
        check(results == NULL, "no half-filled results array is handed out");
        check(sizes == NULL, "no sizes array is handed out");
    }
    uvasync_scheduler_destroy(sched);
    for (int i = 0; i < 40; i++) uv_run(&loop, UV_RUN_NOWAIT);
    uvasync_context_destroy(actx);
    for (int i = 0; i < 20; i++) {
        if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break;
    }
    uv_loop_close(&loop);
}

/* A deadline that cannot be armed must be reported, not skipped. The call
 * sites used to treat "could not set up" as "no deadline", which turns an
 * allocation failure into a wait nothing can end: the client connection
 * keeps the loop alive. */
static void test_combinator_deadline_setup_failure(void) {
    printf("[OOM13] combinator deadline setup failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://oom-deadline");
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "big", big_result_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    uvrpc_async_ctx_t* actx = uvrpc_async_ctx_new(&loop);
    check(actx != NULL, "async context created");
    if (actx) {
        check(uvrpc_async_exec(actx, 5000) == UVRPC_OK, "async block started");
        uvrpc_client_t* clients[1] = {client};
        const char* methods[1] = {"big"};
        const uint8_t* params[1] = {NULL};
        size_t sizes[1] = {0};
        uvrpc_async_result_t** results = NULL;

        /* The block's own timer is already up; the next uv_timer_init is the
         * combinator's deadline. */
        fail_timer_init = 1;
        int rc = uvrpc_async_all(actx, clients, methods, params, sizes,
                                 &results, 1, 300);
        check(fail_timer_init == 0, "the injected failure was consumed");
        check(rc == UVRPC_ERROR_IO, "the deadline setup failure is reported");
        check(results == NULL, "no results are handed out");

        uvrpc_async_ctx_free(actx);
    }

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uvbus_loop_registry_free(registry);
    uv_loop_close(&loop);
}

/* The server makes its own lowercase copy of the method name. When that copy
 * could not be allocated it fell through to the "handler not found" path, so
 * the client was told the method does not exist -- the same mistake
 * decode_request() had already been fixed for one layer below. */
static void test_server_method_lower_alloc_failure(void) {
    printf("[OOM14] server method-name copy allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://oom-method-lower");
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "big", big_result_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    response_seen = 0;
    response_status = 12345;
    /* The decoder duplicates the method name first; the server's lowercase
     * copy is the second one, and that is the allocation this test is about. */
    fail_strdup = 1;
    fail_strdup_skip = 1;
    int rc = uvrpc_client_call(client, "big", NULL, 0, big_result_callback, NULL);
    check(fail_strdup == 0, "the injected failure was consumed");
    check(rc == UVRPC_OK, "the call itself was accepted");
    check(response_seen, "the callback ran");
    check(response_status == UVRPC_ERROR_NO_MEMORY,
          "the allocation failure is reported as such, not as an unknown method");

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uvbus_loop_registry_free(registry);
    uv_loop_close(&loop);
}

/* When the decoder could not materialize the request, the msgid is already
 * known. Dropping the frame silently leaves the caller waiting for its
 * deadline even though the server could say what happened. A malformed frame
 * -- msgid never decoded -- is still dropped. */
static void test_server_reports_decode_oom(void) {
    printf("[OOM15] server reports a decode allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://oom-decode-report");
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "big", big_result_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    response_seen = 0;
    response_status = 12345;
    /* The decoder's own method-name copy is the first strdup. */
    fail_strdup = 1;
    fail_strdup_skip = 0;
    int rc = uvrpc_client_call(client, "big", NULL, 0, big_result_callback, NULL);
    check(fail_strdup == 0, "the injected failure was consumed");
    check(rc == UVRPC_OK, "the call itself was accepted");
    check(response_seen, "the callback ran");
    check(response_status == UVRPC_ERROR_NO_MEMORY,
          "the decode failure is reported to the caller");

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uvbus_loop_registry_free(registry);
    uv_loop_close(&loop);
}

/* A permit is handed out by settling the caller's promise. When that
 * settlement fails (the result copy could not be allocated), the permit was
 * already decremented -- so it was lost with nothing holding it. */
static void test_semaphore_acquire_alloc_failure(void) {
    printf("[OOM16] semaphore acquire promise allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_semaphore_t sem;
    check(uvrpc_semaphore_init(&sem, &loop, 2) == UVRPC_OK, "semaphore init");
    uvrpc_promise_t* promise = uvrpc_promise_create(&loop);
    check(promise != NULL, "promise created");
    if (promise) {
        fail_alloc_size = sizeof(int);
        fail_alloc_skip = 0;
        int rc = uvrpc_semaphore_acquire_async(&sem, promise);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc == UVRPC_ERROR_NO_MEMORY, "the failure is reported");
        check(uvrpc_semaphore_get_available(&sem) == 2,
              "the permit was not consumed");
        uvrpc_promise_destroy(promise);
    }
    uvrpc_semaphore_cleanup(&sem);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The waiter's promise is settled by the semaphore's async callback. If that
 * settlement fails, the waiter used to be freed anyway: the promise never
 * settles and the permit is gone, so the task waiting on it hangs forever. */
static void test_semaphore_waiter_retry(void) {
    printf("[OOM17] semaphore waiter survives a failed settlement\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_semaphore_t sem;
    check(uvrpc_semaphore_init(&sem, &loop, 0) == UVRPC_OK, "semaphore init");
    uvrpc_promise_t* promise = uvrpc_promise_create(&loop);
    check(promise != NULL, "promise created");
    if (promise) {
        check(uvrpc_semaphore_acquire_async(&sem, promise) == UVRPC_OK,
              "waiter queued");
        check(uvrpc_semaphore_get_waiting_count(&sem) == 1, "one waiter");

        fail_alloc_size = sizeof(int);
        fail_alloc_skip = 0;
        check(uvrpc_semaphore_release(&sem) == UVRPC_OK, "release");
        for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(uvrpc_semaphore_get_waiting_count(&sem) == 1,
              "the waiter was kept for the retry");
        check(!uvrpc_promise_is_fulfilled(promise),
              "it is not reported as settled");

        /* The next release retries the settlement. */
        check(uvrpc_semaphore_release(&sem) == UVRPC_OK, "second release");
        for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
        check(uvrpc_promise_is_fulfilled(promise),
              "the waiter is settled on the retry");
        check(uvrpc_semaphore_get_waiting_count(&sem) == 0,
              "no waiter is left behind");
        uvrpc_promise_destroy(promise);
    }
    uvrpc_semaphore_cleanup(&sem);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The combined promise's own result copy can fail after every participant
 * answered. Ignoring that return left it pending forever, and the sync helper
 * reported a timeout for what was an allocation failure. */
static void test_all_sync_combined_alloc_failure(void) {
    printf("[OOM18] all_sync combined result allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    check(p != NULL, "promise created");
    if (p) {
        uint8_t value[61];
        memset(value, 0xab, sizeof(value));
        uvrpc_promise_t* pair[1] = {p};
        uint8_t* result = NULL;
        /* Not 0: the failure path must clear it, not inherit a lucky start. */
        size_t size = 12345;

        check(uvrpc_promise_resolve(p, value, sizeof(value)) == UVRPC_OK,
              "participant resolved");
        /* The packed blob is int count + size_t + payload, and it is copied
         * twice: once into the combined promise by resolve(), once for the
         * caller. Skip the first allocation and fail the copy resolve() makes
         * -- that is the one whose error used to be ignored. */
        fail_alloc_size = sizeof(int) + sizeof(size_t) + sizeof(value);
        fail_alloc_skip = 1;
        int rc = uvrpc_promise_all_sync(pair, 1, &result, &size, &loop);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc == UVRPC_ERROR_NO_MEMORY,
              "the failure is reported, not a timeout");
        check(result == NULL, "no result is handed out");
        uvrpc_promise_destroy(p);
    }
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The rejection is the contract; the message is a convenience. A failed
 * message copy used to cancel the rejection, leaving the promise pending
 * under exactly the allocation pressure that made the copy fail. */
static void test_reject_survives_message_alloc_failure(void) {
    printf("[OOM19] reject survives its message allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    check(p != NULL, "promise created");
    if (p) {
        fail_strdup = 1;
        int rc = uvrpc_promise_reject(p, UVRPC_ERROR_TIMEOUT, "timed out");
        check(fail_strdup == 0, "the injected failure was consumed");
        check(uvrpc_promise_is_rejected(p), "the promise is rejected anyway");
        check(uvrpc_promise_get_error_code(p) == UVRPC_ERROR_TIMEOUT,
              "with its error code");
        check(uvrpc_promise_get_error(p) == NULL,
              "and no message it could not copy");
        (void)rc;
        uvrpc_promise_destroy(p);
    }
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* A wait group settles its completion promise when the count reaches zero.
 * If that settlement's allocation fails, the promise must not stay pending:
 * the waiter has nothing else to wake it. */
static void test_waitgroup_settle_alloc_failure(void) {
    printf("[OOM20] waitgroup completion promise allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_waitgroup_t wg;
    check(uvrpc_waitgroup_init(&wg, &loop) == UVRPC_OK, "waitgroup init");
    uvrpc_promise_t* completion = uvrpc_promise_create(&loop);
    check(completion != NULL, "promise created");
    if (completion) {
        check(uvrpc_waitgroup_add(&wg, 1) == UVRPC_OK, "add");
        check(uvrpc_waitgroup_get_promise(&wg, completion) == UVRPC_OK,
              "promise attached");
        fail_alloc_size = sizeof(int);
        fail_alloc_skip = 0;
        check(uvrpc_waitgroup_done(&wg) == UVRPC_OK, "done");
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(!uvrpc_promise_is_pending(completion),
              "the completion promise is settled anyway");
        check(uvrpc_promise_is_rejected(completion),
              "as a NO_MEMORY rejection");
        uvrpc_promise_destroy(completion);
    }
    uvrpc_waitgroup_cleanup(&wg);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The address is duplicated into the transport at creation. When that copy
 * failed, new() returned a bus whose address was NULL, and the later
 * listen()/connect() reported INVALID_PARAM -- an OOM the caller cannot
 * recognize as retryable. */
static void test_uvbus_address_alloc_failure(void) {
    printf("[OOM22] uvbus address allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_config_t* cfg = uvbus_config_new();
    uvbus_config_set_loop(cfg, &loop);
    uvbus_config_set_address(cfg, "inproc://oom-address");
    uvbus_config_set_transport(cfg, UVBUS_TRANSPORT_INPROC);

    fail_strdup = 1;
    uvbus_t* bus = uvbus_server_new(cfg);
    check(fail_strdup == 0, "the injected failure was consumed");
    check(bus == NULL, "the allocation failure is reported at creation");
    if (bus) uvbus_free(bus);

    uvbus_config_free(cfg);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* allSettled's combined blob is copied into the promise as well; a failure
 * there must reject it instead of leaving it pending forever. */
static void test_all_settled_combined_alloc_failure(void) {
    printf("[OOM23] allSettled combined result allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    uvrpc_promise_t* combined = uvrpc_promise_create(&loop);
    check(p != NULL && combined != NULL, "promises created");
    if (p && combined) {
        uint8_t value[61];
        memset(value, 0xab, sizeof(value));
        uvrpc_promise_t* pair[1] = {p};

        check(uvrpc_promise_all_settled(pair, 1, combined, &loop) == UVRPC_OK,
              "allSettled registered");
        check(uvrpc_promise_resolve(p, value, sizeof(value)) == UVRPC_OK,
              "participant resolved");
        /* Blob = int count + status + size_t + payload, and it is copied
         * twice: once for the blob, once by resolve(). Skip the first. */
        fail_alloc_size = sizeof(int) + sizeof(uint8_t) + sizeof(size_t) + sizeof(value);
        fail_alloc_skip = 1;
        for (int i = 0; i < 40 && uvrpc_promise_is_pending(combined); i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(uvrpc_promise_is_rejected(combined),
              "the combined promise is rejected, not left pending");
        check(uvrpc_promise_get_error_code(combined) == UVRPC_ERROR_NO_MEMORY,
              "reported as NO_MEMORY");
    }
    if (p) uvrpc_promise_destroy(p);
    if (combined) uvrpc_promise_destroy(combined);
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The sync helper copies the combined payload one last time for its caller.
 * That copy can fail after everything else succeeded; it must be reported as
 * NO_MEMORY with no result handed out, not as a success with a NULL buffer. */
static void test_all_sync_final_copy_failure(void) {
    printf("[OOM24] all_sync final result copy failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    check(p != NULL, "promise created");
    if (p) {
        uint8_t value[61];
        memset(value, 0xab, sizeof(value));
        uvrpc_promise_t* pair[1] = {p};
        uint8_t* result = NULL;
        /* Not 0: the failure path must clear it, not inherit a lucky start. */
        size_t size = 12345;

        check(uvrpc_promise_resolve(p, value, sizeof(value)) == UVRPC_OK,
              "participant resolved");
        /* Same blob size three times: the blob, resolve()'s copy into the
         * combined promise, and the final copy for the caller. Fail the last. */
        fail_alloc_size = sizeof(int) + sizeof(size_t) + sizeof(value);
        fail_alloc_skip = 2;
        int rc = uvrpc_promise_all_sync(pair, 1, &result, &size, &loop);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc == UVRPC_ERROR_NO_MEMORY, "the copy failure is reported");
        check(result == NULL && size == 0, "no result is handed out");
        uvrpc_promise_destroy(p);
    }
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The TCP listener allocates its client table before it binds. A failure
 * there used to go unnoticed: listen reported OK and the first accepted
 * connection stored through a NULL array. */
static void test_tcp_listen_client_alloc_failure(void) {
    printf("[OOM25] tcp listen client table allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);

    int port = acceptance_free_port();
    check(port > 0, "a free port");
    char address[64];
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, address);
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL, "server created");
    if (server) {
        fail_alloc_size = sizeof(void*) * UVBUS_INITIAL_CLIENT_CAPACITY;
        fail_alloc_skip = 0;
        int rc = uvrpc_server_start(server);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc == UVRPC_ERROR_NO_MEMORY, "the allocation failure is reported");
        uvrpc_server_free(server);
    }
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* INPROC's listener allocates its client table too, and did not check it:
 * listen reported OK with a NULL table, and the first connecting client was
 * stored through it. Same shape as [OOM25], one transport over. */
static void test_inproc_listen_client_alloc_failure(void) {
    printf("[OOM26] inproc listen client table allocation failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    check(registry != NULL, "registry created");
    if (registry) {
        uvrpc_config_t* cfg = uvrpc_config_new();
        uvrpc_config_set_loop(cfg, &loop);
        uvrpc_config_set_address(cfg, "inproc://oom26");
        uvrpc_config_set_loop_registry(cfg, registry);
        uvrpc_server_t* server = uvrpc_server_create(cfg);
        uvrpc_config_free(cfg);
        check(server != NULL, "server created");
        if (server) {
            fail_alloc_size = sizeof(void*) * UVBUS_INITIAL_CLIENT_CAPACITY;
            fail_alloc_skip = 0;
            int rc = uvrpc_server_start(server);
            check(fail_alloc_size == 0, "the injected failure was consumed");
            check(rc == UVRPC_ERROR_NO_MEMORY, "the allocation failure is reported");
            uvrpc_server_free(server);
        }
        uvbus_loop_registry_free(registry);
    }
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The read-buffer alloc callback is allowed to fail. libuv then reports
 * UV_ENOBUFS to the read callback -- it is not the peer going away, the bytes
 * are still queued and libuv reads again on a later turn. TCP and IPC treated
 * every negative nread but EOF as a peer failure: the server forgot the
 * client and closed it, the client cleared is_connected. Under memory
 * pressure a healthy connection was dropped and its pending call left to
 * time out. */
static void run_read_alloc_failure_case(const char* label, const char* address) {
    printf("      %s\n", label);
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, address);
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "big", big_result_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 50; i++) uv_run(&loop, UV_RUN_NOWAIT);

    response_seen = 0;
    response_status = 12345;
    /* The accepted connection's 64 KB read buffer is the next allocation of
     * exactly this size; failing it makes libuv report UV_ENOBUFS. */
    fail_alloc_size = 65536;
    fail_alloc_skip = 0;
    int rc = uvrpc_client_call(client, "big", NULL, 0, big_result_callback, NULL);
    check(rc == UVRPC_OK, "the call is accepted");

    for (int i = 0; i < 500 && !response_seen; i++) uv_run(&loop, UV_RUN_NOWAIT);
    check(fail_alloc_size == 0, "the injected failure was consumed");
    check(response_seen, "the connection survived the allocation failure");
    check(response_status == UVRPC_OK, "the response is a success");

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

static void test_read_alloc_failure_is_not_a_disconnect(void) {
    printf("[OOM27] read buffer allocation failure is not a disconnect\n");
    char address[128];
    int port = acceptance_free_port();
    check(port > 0, "a free port");
    if (port <= 0) return;
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);
    run_read_alloc_failure_case("TCP", address);
    snprintf(address, sizeof(address), "ipc:///tmp/uvrpc_oom27_%d.sock", (int)getpid());
    unlink(address + 6);
    run_read_alloc_failure_case("IPC", address);
}

/* A frame that cannot be copied is one lost request, not a lost stream.
 * read_pos was reset, so every frame already buffered behind the failed one
 * was discarded too -- and if the buffer ended mid-frame, everything after it
 * was parsed at the wrong offset. Skipping exactly the failed frame keeps the
 * stream aligned. */
static int skipped_frame_calls;

static void counting_handler(uvrpc_request_t* req, void* ctx) {
    (void)req;
    (void)ctx;
    skipped_frame_calls++;
}

static void run_frame_alloc_failure_case(const char* label, const char* address) {
    printf("      %s\n", label);
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, address);
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    check(server != NULL && client != NULL, "server and client created");
    if (!server || !client) {
        if (client) uvrpc_client_free(client);
        if (server) uvrpc_server_free(server);
        for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "count", counting_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    check(uvrpc_client_connect(client) == UVRPC_OK, "connect accepted");
    for (int i = 0; i < 50; i++) uv_run(&loop, UV_RUN_NOWAIT);

    /* Warm-up: the first read allocates the connection's 64 KB read buffer.
     * Without it the injected failure below would hit that allocation
     * instead of the frame copy. */
    skipped_frame_calls = 0;
    check(uvrpc_client_call_oneway(client, "count", NULL, 0) == UVRPC_OK,
          "warm-up request accepted");
    for (int i = 0; i < 500 && skipped_frame_calls == 0; i++) uv_run(&loop, UV_RUN_NOWAIT);
    check(skipped_frame_calls == 1, "the warm-up request ran");
    skipped_frame_calls = 0;

    enum { REQUESTS = 30 };
    uint8_t params[2000];
    memset(params, 0x5a, sizeof(params));
    for (int i = 0; i < REQUESTS; i++) {
        check(uvrpc_client_call_oneway(client, "count", params, sizeof(params)) == UVRPC_OK,
              "oneway request accepted");
    }

    /* Nothing else in flight is this large: the read buffer already exists
     * and the requests were encoded before this line, so the next big
     * allocation is the server's per-frame copy. */
    fail_alloc_min_size = 1500;
    for (int i = 0; i < 2000 && fail_alloc_min_size != 0; i++) uv_run(&loop, UV_RUN_NOWAIT);
    check(fail_alloc_min_size == 0, "the injected frame-copy failure was consumed");
    for (int i = 0; i < 2000 && skipped_frame_calls < REQUESTS - 1; i++) uv_run(&loop, UV_RUN_NOWAIT);
    check(skipped_frame_calls == REQUESTS - 1,
          "every frame but the one that could not be copied was dispatched");

    uvrpc_client_free(client);
    uvrpc_server_free(server);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

static void test_frame_alloc_failure_keeps_framing(void) {
    printf("[OOM29] frame copy allocation failure keeps the stream framed\n");
    char address[128];
    int port = acceptance_free_port();
    check(port > 0, "a free port");
    if (port <= 0) return;
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);
    run_frame_alloc_failure_case("TCP", address);
    snprintf(address, sizeof(address), "ipc:///tmp/uvrpc_oom29_%d.sock", (int)getpid());
    unlink(address + 6);
    run_frame_alloc_failure_case("IPC", address);
}

/* The batch entry clears both outputs before anything can fail, and the
 * partial-failure path further down keeps that promise. The two result arrays
 * are allocated back to back; when the second allocation failed, the first was
 * freed but the caller's variable kept pointing at it -- so a caller that
 * releases on error (the documented pattern) would free it twice. */
static void batch_noop_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    uvrpc_promise_resolve(promise, (const uint8_t*)"x", 1);
}

static void test_batch_result_alloc_failure_clears_outputs(void) {
    printf("[OOM30] batch result allocation failure clears both outputs\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    check(ctx != NULL, "async context created");
    uvasync_scheduler_t* scheduler = ctx ? uvasync_scheduler_create(ctx, 0) : NULL;
    check(scheduler != NULL, "scheduler created");

    if (scheduler) {
        enum { COUNT = 100 };
        uvasync_task_t tasks[COUNT];
        for (int i = 0; i < COUNT; i++) {
            tasks[i].fn = batch_noop_task;
            tasks[i].data = NULL;
            tasks[i].promise = NULL;
            tasks[i].user_data = NULL;
        }
        uint8_t** results = (uint8_t**)0x1;
        size_t* result_sizes = (size_t*)0x1;
        /* promises[] and contexts[] are each COUNT * sizeof(void*) too; skip
         * both so the failure lands on the results array. */
        fail_alloc_size = sizeof(void*) * COUNT;
        fail_alloc_skip = 2;
        int rc = uvasync_submit_batch_and_wait(scheduler, tasks, COUNT,
                                               &results, &result_sizes, 1000);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc == UVASYNC_ERROR_NO_MEMORY, "the allocation failure is reported");
        check(results == NULL, "results is cleared");
        check(result_sizes == NULL, "result_sizes is cleared even when it was allocated");
        uvasync_scheduler_destroy(scheduler);
    }
    uvasync_context_destroy(ctx);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

/* The server's client-tracking array starts at 128 entries. When it has to
 * grow and the realloc fails, the request used to be dropped without a word:
 * the client was connected, waited for an answer, and only its deadline ended
 * the wait. Every other refusal path answers with an error frame. */
static int ping_seen;
static int ping_status;

static void ping_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)"p", 1);
}

static void ping_callback(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    ping_seen++;
    ping_status = resp->status;
}

/* A batch that fails partway has already submitted some tasks. Their permit
 * callbacks are queued (the permit was granted immediately), so the cleanup in
 * the failure path has to mark them abandoned -- otherwise their task
 * functions run after the caller was told the batch failed, using data the
 * caller may free as soon as it sees the error. */
static int abandoned_task_ran;

static void abandoned_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    (void)promise;
    abandoned_task_ran++;
}

static void test_batch_submit_failure_abandons_earlier_tasks(void) {
    printf("[OOM31] batch submit failure abandons earlier tasks\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    check(ctx != NULL, "async context created");
    uvasync_scheduler_t* scheduler = ctx ? uvasync_scheduler_create(ctx, 0) : NULL;
    check(scheduler != NULL, "scheduler created");

    if (scheduler) {
        enum { COUNT = 3 };
        uvasync_task_t tasks[COUNT];
        for (int i = 0; i < COUNT; i++) {
            tasks[i].fn = abandoned_task;
            tasks[i].data = NULL;
            tasks[i].promise = NULL;
            tasks[i].user_data = NULL;
        }

        uint8_t** results = (uint8_t**)0x1;
        size_t* result_sizes = (size_t*)0x1;

        abandoned_task_ran = 0;
        /* Three result promises are created first, then each task allocates
         * its task context and its permit promise. Skip the three creates and
         * the first task's permit promise, so the second task fails. */
        fail_alloc_size = sizeof(uvrpc_promise_t);
        fail_alloc_skip = 4;
        int rc = uvasync_submit_batch_and_wait(scheduler, tasks, COUNT,
                                               &results, &result_sizes, 1000);
        check(fail_alloc_size == 0, "the injected failure was consumed");
        check(rc == UVASYNC_ERROR_NO_MEMORY, "the submit failure is reported");
        check(results == NULL && result_sizes == NULL, "outputs are cleared");

        for (int i = 0; i < 50; i++) uv_run(&loop, UV_RUN_NOWAIT);
        check(abandoned_task_ran == 0,
              "the admitted task never ran after the batch failed");

        /* The same batch failing one step earlier, while the result promises
         * are being created: the promises made so far must be released (only
         * a checker sees a leak here) and the outputs stay cleared. */
        results = (uint8_t**)0x1;
        result_sizes = (size_t*)0x1;
        fail_alloc_size = sizeof(uvrpc_promise_t);
        fail_alloc_skip = 1;   /* the second result promise fails */
        rc = uvasync_submit_batch_and_wait(scheduler, tasks, COUNT,
                                           &results, &result_sizes, 1000);
        check(fail_alloc_size == 0, "the second injected failure was consumed");
        check(rc == UVASYNC_ERROR_NO_MEMORY, "the promise failure is reported");
        check(results == NULL && result_sizes == NULL, "outputs stay cleared");

        uvasync_scheduler_destroy(scheduler);
    }
    uvasync_context_destroy(ctx);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

static void test_server_client_table_grow_failure(void) {
    printf("[OOM28] server client tracking table growth failure\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    check(registry != NULL, "registry created");
    if (!registry) {
        uv_loop_close(&loop);
        return;
    }

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://oom-table-growth");
    uvrpc_server_t* server = uvrpc_server_create(cfg);
    check(server != NULL, "server created");
    if (!server) {
        uvrpc_config_free(cfg);
        uvbus_loop_registry_free(registry);
        uv_loop_close(&loop);
        return;
    }

    check(uvrpc_server_register(server, "ping", ping_handler, NULL) == UVRPC_OK,
          "handler registered");
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");

    enum { CAPACITY = 128, TOTAL = CAPACITY + 1 };
    uvrpc_client_t* clients[TOTAL];
    memset(clients, 0, sizeof(clients));
    int created = 0;
    for (int i = 0; i < TOTAL; i++) {
        clients[i] = uvrpc_client_create(cfg);
        check(clients[i] != NULL, "client created");
        if (!clients[i]) break;
        check(uvrpc_client_connect(clients[i]) == UVRPC_OK, "client connected");
        created++;
    }

    /* Fill every tracking slot, one distinct client each. INPROC delivers
     * inline, so each answer has already run when the call returns. */
    for (int i = 0; i < CAPACITY && i < created; i++) {
        check(uvrpc_client_call(clients[i], "ping", NULL, 0, ping_callback, NULL) == UVRPC_OK,
              "filling call accepted");
    }
    check(ping_seen == CAPACITY, "the filling calls were answered");

    if (created == TOTAL) {
        ping_seen = 0;
        ping_status = 12345;
        /* 128 -> 256 entries. INPROC's own client table is a different size
         * at this point (160 entries), so this hits the server's array. */
        fail_realloc_size = sizeof(void*) * 256;
        check(uvrpc_client_call(clients[CAPACITY], "ping", NULL, 0, ping_callback, NULL) == UVRPC_OK,
              "the call on a full table is accepted");
        check(fail_realloc_size == 0, "the injected realloc failure was consumed");
        check(ping_seen == 1, "the client is answered instead of dropped");
        check(ping_status == UVRPC_ERROR_NO_MEMORY,
              "the growth failure is reported as NO_MEMORY");

        /* The same request once the table can grow: the failure above must
         * not have left the array or its capacity half-updated. This is also
         * the only case that runs the growth success path at all.
         *
         * Reverse control: dropping the capacity update survives (a stale
         * capacity only redoes the same realloc), while dropping the array
         * update corrupts the heap past the old table and hangs the run. So
         * this pins the end-to-end behavior, not the capacity field. */
        ping_seen = 0;
        ping_status = 12345;
        check(uvrpc_client_call(clients[CAPACITY], "ping", NULL, 0, ping_callback, NULL) == UVRPC_OK,
              "the retried call is accepted");
        check(ping_seen == 1, "the client is answered after the table grows");
        check(ping_status == UVRPC_OK, "the answer is a success");
        check(uvrpc_server_get_client_count(server) == TOTAL,
              "every connected client is tracked");
    }

    for (int i = 0; i < TOTAL; i++) {
        if (clients[i]) uvrpc_client_free(clients[i]);
    }
    uvrpc_server_free(server);
    uvrpc_config_free(cfg);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uvbus_loop_registry_free(registry);
    uv_loop_close(&loop);
}

/* A failed setter must not destroy the state it was replacing. set_address
 * freed the old address first, so an allocation failure left a config with no
 * address at all -- one that could no longer create a server. */
static void test_config_set_address_failure_keeps_old(void) {
    printf("[OOM32] config set_address failure keeps the previous address\n");
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_config_t* cfg = uvrpc_config_new();
    check(cfg != NULL, "config created");
    if (cfg) {
        uvrpc_config_set_loop(cfg, &loop);
        check(uvrpc_config_set_address(cfg, "inproc://keep-me") != NULL,
              "the first address is accepted");

        /* The address copy goes through uvrpc_strdup, which this binary wraps. */
        fail_strdup = 1;
        fail_strdup_skip = 0;
        check(uvrpc_config_set_address(cfg, "inproc://other") == NULL,
              "the failed set is reported");
        check(fail_strdup == 0, "the injected failure was consumed");

        /* Creating a server needs the address, so this is the observable
         * half: it fails if the failed setter threw the old one away. */
        uvrpc_server_t* server = uvrpc_server_create(cfg);
        check(server != NULL, "the config is still usable after the failed set");
        if (server) uvrpc_server_free(server);

        uvrpc_config_free(cfg);
    }
    for (int i = 0; i < 20; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    uv_loop_close(&loop);
}

int main(void) {
    test_encoder_finalize_failure();
    test_inproc_strdup_failure();
    test_decode_request_method_alloc_failure();
    test_client_create_msgid_alloc_failure();
    test_client_create_bus_config_alloc_failure();
    test_submit_accounting_rollback();
    test_client_response_copy_alloc_failure();
    test_async_response_copy_alloc_failure();
    test_concurrent_result_alloc_failure();
    test_promise_all_result_copy_failure();
    test_promise_all_settled_result_copy_failure();
    test_all_settled_combined_alloc_failure();
    test_batch_wait_result_copy_failure();
    test_combinator_deadline_setup_failure();
    test_server_method_lower_alloc_failure();
    test_server_reports_decode_oom();
    test_semaphore_acquire_alloc_failure();
    test_semaphore_waiter_retry();
    test_all_sync_combined_alloc_failure();
    test_reject_survives_message_alloc_failure();
    test_waitgroup_settle_alloc_failure();
    test_uvbus_address_alloc_failure();
    test_all_sync_final_copy_failure();
    test_tcp_listen_client_alloc_failure();
    test_inproc_listen_client_alloc_failure();
    test_read_alloc_failure_is_not_a_disconnect();
    test_frame_alloc_failure_keeps_framing();
    test_batch_result_alloc_failure_clears_outputs();
    test_batch_submit_failure_abandons_earlier_tasks();
    test_config_set_address_failure_keeps_old();
    test_server_client_table_grow_failure();

    if (failures == 0) {
        printf("review OOM regressions: OK\n");
        return 0;
    }
    printf("review OOM regressions: %d failure(s)\n", failures);
    return 1;
}
