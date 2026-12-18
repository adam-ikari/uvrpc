/*
 * Fault-injection negative tests for the three allocation-failure paths the
 * normal suite cannot reach. Link-time --wrap redirects the library's calls
 * to these wrappers; each wrapper fails exactly one chosen allocation and then
 * lets every later one through, so the test observes the error path in
 * isolation. The old code either crashed or left accounting inconsistent.
 */
#include <stdio.h>
#include <string.h>

#include "uvrpc.h"
#include "uvrpc_allocator.h"
#include "uvrpc_primitives.h"
#include "uvrpc_flatbuffers.h"
#include "uvbus.h"
#include "uvasync.h"
#include <flatcc/flatcc_builder.h>

static int failures;
static int fail_finalize;
static int fail_strdup;
static int fail_promise_alloc;

void* __real_uvrpc_alloc(size_t size);
char* __real_uvrpc_strdup(const char* s);
void* __real_flatcc_builder_finalize_buffer(flatcc_builder_t* B, size_t* size_out);

void* __wrap_uvrpc_alloc(size_t size) {
    if (fail_promise_alloc && size == sizeof(uvrpc_promise_t)) {
        fail_promise_alloc = 0;
        return NULL;
    }
    return __real_uvrpc_alloc(size);
}

char* __wrap_uvrpc_strdup(const char* s) {
    if (fail_strdup) {
        fail_strdup = 0;
        return NULL;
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

static void noop_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    (void)promise;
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

int main(void) {
    test_encoder_finalize_failure();
    test_inproc_strdup_failure();
    test_decode_request_method_alloc_failure();
    test_submit_accounting_rollback();

    if (failures == 0) {
        printf("review OOM regressions: OK\n");
        return 0;
    }
    printf("review OOM regressions: %d failure(s)\n", failures);
    return 1;
}
