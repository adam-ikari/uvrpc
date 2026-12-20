/*
 * Negative tests for the async / primitive defects found in the 2026-11-27
 * review. Several are only visible under ASan (the CI sanitizer job builds this
 * same file with -fsanitize=address and the system allocator); the rest assert
 * return codes or result values in a plain build.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <uv.h>

#include "uvrpc.h"
#include "uvrpc_allocator.h"
#include "uvrpc_async.h"
#include "uvasync.h"
#include "uvrpc_primitives.h"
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

/* uv_close() only queues the close. Give every queued close a turn before the
 * loop itself is released, so LeakSanitizer does not report the loop as leaked
 * merely because a handle was still on its queue. */
static void close_loop(uv_loop_t* loop) {
    pump(loop, 100);
    uv_loop_close(loop);
}

/* A1: the permit promise used to be freed from inside its own callback. */
static int task_runs;
static void simple_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    task_runs++;
    static const uint8_t value = 7;
    uvrpc_promise_resolve(promise, &value, 1);
}

static void test_permit_promise(void) {
    printf("[A1] permit promise lifetime\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 1);
    check(sched != NULL, "scheduler created");
    if (!sched) { uvasync_context_destroy(ctx); uv_loop_close(&loop); return; }

    uvrpc_promise_t* promise = uvrpc_promise_create(&loop);
    task_runs = 0;
    check(uvasync_submit(sched, simple_task, NULL, promise) == UVASYNC_OK, "submit");
    pump(&loop, 20);
    check(task_runs == 1, "task ran");
    if (promise) uvrpc_promise_destroy(promise);
    pump(&loop, 10);
    uvasync_scheduler_destroy(sched);
    pump(&loop, 20);
    uvasync_context_destroy(ctx);
    pump(&loop, 10);
    close_loop(&loop);
}

/* A3: one timeout used to poison every later await in the same block. */
typedef struct {
    uv_timer_t timer;
    uvrpc_request_t req;
} delayed_reply_t;

static void delayed_closed(uv_handle_t* handle) {
    uvrpc_free(handle->data);
}

static void delayed_send(uv_timer_t* handle) {
    delayed_reply_t* d = (delayed_reply_t*)handle->data;
    static const uint8_t ok[2] = {'o','k'};
    uvrpc_request_send_response(&d->req, UVRPC_OK, ok, sizeof(ok));
    uv_close((uv_handle_t*)handle, delayed_closed);
}

/* A server that answers only after the caller's await deadline has passed. The
 * late callback is still holding the async context, which is what makes the
 * deferred-free path observable. */
static void silent_handler(uvrpc_request_t* req, void* ctx) {
    uv_loop_t* loop = (uv_loop_t*)ctx;
    delayed_reply_t* d = (delayed_reply_t*)uvrpc_alloc(sizeof(delayed_reply_t));
    if (!d || !loop) { uvrpc_request_free(req); return; }
    uv_timer_init(loop, &d->timer);
    d->timer.data = d;
    d->req = *req;
    uv_timer_start(&d->timer, delayed_send, 200, 0);
    uvrpc_request_free(req);
}

static void echo_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    static const uint8_t ok[2] = {'o','k'};
    uvrpc_request_send_response(req, UVRPC_OK, ok, sizeof(ok));
    uvrpc_request_free(req);
}

static void test_timeout_is_per_call(void) {
    printf("[A3] timeout does not poison the next await\n");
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
    uvrpc_server_register(server, "silent", silent_handler, &loop);
    uvrpc_server_register(server, "echo", echo_handler, NULL);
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

    uvrpc_async_ctx_t* actx = uvrpc_async_ctx_new(&loop);
    check(uvrpc_async_exec(actx, 100) == UVRPC_OK, "async block");
    uvrpc_async_result_t* result = NULL;
    check(uvrpc_client_call_async(actx, client, "silent", NULL, 0, &result) ==
          UVRPC_ERROR_TIMEOUT, "first await times out");
    result = NULL;
    check(uvrpc_client_call_async(actx, client, "echo", NULL, 0, &result) ==
          UVRPC_OK, "second await in the same block succeeds");
    check(result != NULL, "second await produced a result");
    if (result) uvrpc_async_result_free(result);

    /* Let the delayed reply land: its callback is the outstanding holder the
     * context free has to wait for. */
    usleep(250000);
    pump(&loop, 100);

    uvrpc_async_ctx_free(actx);
    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    pump(&loop, 20);
    close_loop(&loop);
}

/* A9: a late answer from an abandoned await must not answer the next await.
 * The client keeps the pending slot of a timed-out call, so its response
 * still arrives later; without a per-call identity the callback writes into
 * whatever slot the *current* await is using. */
typedef struct {
    uv_timer_t timer;
    uvrpc_request_t req;
    char payload[16];
    size_t payload_size;
} late_reply_t;

static void late_send(uv_timer_t* handle) {
    late_reply_t* d = (late_reply_t*)handle->data;
    uvrpc_request_send_response(&d->req, UVRPC_OK,
                                (const uint8_t*)d->payload, d->payload_size);
    uv_close((uv_handle_t*)handle, delayed_closed);
}

/* params is "delay_ms:payload": the answer comes late and says which call it
 * belongs to. */
static void late_handler(uvrpc_request_t* req, void* ctx) {
    uv_loop_t* loop = (uv_loop_t*)ctx;
    late_reply_t* d = (late_reply_t*)uvrpc_alloc(sizeof(late_reply_t));
    int delay_ms = 0;
    if (!d || !loop || !req->params) {
        uvrpc_free(d);
        uvrpc_request_free(req);
        return;
    }
    memset(d, 0, sizeof(*d));
    if (sscanf((const char*)req->params, "%d,%15s", &delay_ms, d->payload) != 2 ||
        delay_ms <= 0) {
        uvrpc_free(d);
        uvrpc_request_free(req);
        return;
    }
    d->payload_size = strlen(d->payload);
    d->req = *req;
    uv_timer_init(loop, &d->timer);
    d->timer.data = d;
    uv_timer_start(&d->timer, late_send, (uint64_t)delay_ms, 0);
    uvrpc_request_free(req);
}

static void test_late_response_does_not_answer_next_await(void) {
    printf("[A9] late response does not answer the next await\n");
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
    uvrpc_server_register(server, "late", late_handler, &loop);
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

    uvrpc_async_ctx_t* actx = uvrpc_async_ctx_new(&loop);
    check(uvrpc_async_exec(actx, 5000) == UVRPC_OK, "async block");
    uvrpc_async_result_t* result = NULL;
    /* Abandoned at 100 ms; its answer arrives at ~500 ms. */
    check(uvrpc_async_timeout(actx, client, "late",
                              (const uint8_t*)"500,first", 10, &result, 100) ==
              UVRPC_ERROR_TIMEOUT,
          "first await times out");
    check(result == NULL, "timed-out await hands out no result");
    result = NULL;
    /* Answers at ~1000 ms: the stale answer must not be taken for this one. */
    int rc = uvrpc_client_call_async(actx, client, "late",
                                     (const uint8_t*)"1000,second", 12, &result);
    check(rc == UVRPC_OK, "second await succeeds");
    check(result != NULL && result->result_size == 6 &&
              memcmp(result->result, "second", 6) == 0,
          "second await got its own answer");
    if (result) uvrpc_async_result_free(result);

    usleep(200000);
    pump(&loop, 100);
    uvrpc_async_ctx_free(actx);
    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    pump(&loop, 20);
    close_loop(&loop);
}

static void timer_noop(uv_timer_t* handle) { (void)handle; }

/* A2: freeing the context after an await timed out left the delayed response
 * callback pointing at freed memory. The new code holds the context until the
 * last callback has run; ASan turns the old behaviour into a use-after-free. */
static void test_late_response_after_ctx_free(void) {
    printf("[A2] late response after ctx free\n");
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
    uvrpc_server_register(server, "silent", silent_handler, &loop);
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

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    uvrpc_async_exec(ctx, 50);
    uvrpc_async_result_t* result = NULL;
    check(uvrpc_client_call_async(ctx, client, "silent", NULL, 0, &result) ==
          UVRPC_ERROR_TIMEOUT, "await timed out before the reply");
    uvrpc_async_ctx_free(ctx);
    usleep(250000);
    pump(&loop, 100);

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    close_loop(&loop);
}

/* A4: the permit callback overwrote the waiter's wakeup callback. */
static void test_submit_and_wait(void) {
    printf("[A4] submit_and_wait with a referenced handle\n");
    uv_loop_t loop;
    uv_loop_init(&loop);

    uv_timer_t timer;
    uv_timer_init(&loop, &timer);
    uv_timer_start(&timer, timer_noop, 10, 10);

    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 1);
    uint8_t* result = NULL;
    size_t result_size = 0;
    int rc = uvasync_submit_and_wait(sched, simple_task, NULL,
                                     &result, &result_size, 2000);
    check(rc == UVASYNC_OK, "submit_and_wait succeeded");
    check(result != NULL && result_size == 1, "result delivered");
    check(result != NULL && *result == 7, "result bytes outlive the promise");
    uvrpc_free(result);

    uv_timer_stop(&timer);
    uv_close((uv_handle_t*)&timer, NULL);
    uvasync_scheduler_destroy(sched);
    pump(&loop, 30);
    uvasync_context_destroy(ctx);
    pump(&loop, 10);
    close_loop(&loop);
}

/* A13: uvasync_scheduler_get_concurrency_limit() reports the semaphores
 * *available* permits, not the configured limit. While tasks are in flight
 * (or queued) that number is lower than the limit, so a caller sizing work
 * from it sees the scheduler shrink exactly when it is busy. */
static void slow_task(void* data, uvrpc_promise_t* promise) {
    int* ran = (int*)data;
    (*ran)++;
    uvrpc_promise_resolve(promise, NULL, 0);
}

/* A task that keeps its permit: the promise is left pending, so the scheduler
 * cannot hand the permit to the next task until the test settles it. */
static void held_task(void* data, uvrpc_promise_t* promise) {
    (void)promise;
    int* started = (int*)data;
    (*started)++;
}

static void test_concurrency_limit_readback(void) {
    printf("[A13] concurrency limit readback\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 2);
    check(sched != NULL, "scheduler created");
    if (!sched) { uvasync_context_destroy(ctx); uv_loop_close(&loop); return; }

    check(uvasync_scheduler_get_concurrency_limit(sched) == 2,
          "idle scheduler reports its limit");

    int ran = 0;
    uvrpc_promise_t* ps[2];
    for (int i = 0; i < 2; i++) {
        ps[i] = uvrpc_promise_create(&loop);
        check(uvasync_submit(sched, slow_task, &ran, ps[i]) == UVASYNC_OK, "submit");
    }
    /* The configured limit is a property of the scheduler, so it must not
     * depend on how many permits happen to be free right now: each of the two
     * running tasks holds one, and the getter used to report only what was
     * left (0). */
    check(uvasync_scheduler_get_concurrency_limit(sched) == 2,
          "busy scheduler still reports its limit, not free permits");
    pump(&loop, 30);
    check(uvasync_scheduler_get_concurrency_limit(sched) == 2,
          "the limit is unchanged once the tasks have run");

    /* set_concurrency is the documented way to change it at runtime, and the
     * getter has to agree with it. */
    check(uvasync_scheduler_set_concurrency(sched, 5) == UVASYNC_OK,
          "set_concurrency accepted");
    check(uvasync_scheduler_get_concurrency_limit(sched) == 5,
          "the getter reports the new limit");
    check(uvasync_scheduler_set_concurrency(sched, -1) ==
              UVASYNC_ERROR_SCHEDULER_CONCURRENCY_INVALID,
          "a negative limit is refused");
    check(uvasync_scheduler_get_concurrency_limit(sched) == 5,
          "a refused change leaves the limit alone");
    pump(&loop, 30);
    check(ran == 2, "both tasks ran");
    for (int i = 0; i < 2; i++) {
        uvrpc_promise_destroy(ps[i]);
    }

    /* The limit is not only a number to read back: it gates how many tasks
     * run. Lowering it has to hold back the next submit, and raising it has
     * to admit the one already waiting -- the header documents exactly that
     * dynamic use, while set_concurrency used to change only the read-back. */
    check(uvasync_scheduler_set_concurrency(sched, 1) == UVASYNC_OK,
          "limit lowered to 1");
    int started = 0;
    uvrpc_promise_t* held[2];
    for (int i = 0; i < 2; i++) {
        held[i] = uvrpc_promise_create(&loop);
        check(uvasync_submit(sched, held_task, &started, held[i]) == UVASYNC_OK,
              "held task submitted");
    }
    pump(&loop, 30);
    check(started == 1, "a limit of 1 starts only one held task");
    check(uvasync_scheduler_get_pending_count(sched) == 1,
          "the second held task waits for a permit");
    check(uvasync_scheduler_set_concurrency(sched, 2) == UVASYNC_OK,
          "limit raised to 2");
    pump(&loop, 30);
    check(started == 2, "raising the limit admits the waiting task");
    for (int i = 0; i < 2; i++) {
        uvrpc_promise_resolve(held[i], NULL, 0);
    }
    pump(&loop, 30);
    check(uvasync_scheduler_get_active_count(sched) == 0,
          "both held tasks completed");
    for (int i = 0; i < 2; i++) {
        uvrpc_promise_destroy(held[i]);
    }
    pump(&loop, 10);

    uvasync_scheduler_destroy(sched);
    pump(&loop, 30);
    uvasync_context_destroy(ctx);
    pump(&loop, 10);
    close_loop(&loop);
}

/* A15: reset_stats() cleared only the snapshot. get_stats() copies the
 * scheduler counters into it on every read, so the next read restored the
 * old totals and a reset never took. */
/* A16: the stats block is optional -- create() returns a working scheduler
 * even when it could not be allocated -- so the task callbacks must skip the
 * accounting instead of dereferencing NULL. */
static void test_scheduler_without_stats(void) {
    printf("[A16] a scheduler without a stats block still runs tasks\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 2);
    check(sched != NULL, "scheduler created");
    if (!sched) { uvasync_context_destroy(ctx); uv_loop_close(&loop); return; }
    /* The only way to reach the state is the allocation failing; free the
     * block to stand in for that. destroy() handles a NULL stats. */
    free(sched->stats);
    sched->stats = NULL;
    check(uvasync_scheduler_get_stats(sched) == NULL, "no stats to read");
    int ran = 0;
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    check(uvasync_submit(sched, slow_task, &ran, p) == UVASYNC_OK, "submit");
    check(uvasync_scheduler_wait_all(sched, 5000) == UVASYNC_OK, "wait_all");
    check(ran == 1, "the task ran despite the missing stats");
    uvrpc_promise_destroy(p);
    uvasync_scheduler_destroy(sched);
    pump(&loop, 30);
    uvasync_context_destroy(ctx);
    pump(&loop, 10);
    close_loop(&loop);
}

static void test_reset_stats(void) {
    printf("[A15] reset_stats actually resets\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 2);
    check(sched != NULL, "scheduler created");
    if (!sched) { uvasync_context_destroy(ctx); uv_loop_close(&loop); return; }
    int ran = 0;
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    check(uvasync_submit(sched, slow_task, &ran, p) == UVASYNC_OK, "submit");
    check(uvasync_scheduler_wait_all(sched, 5000) == UVASYNC_OK, "wait_all");
    uvrpc_promise_destroy(p);
    const uvasync_stats_t* st = uvasync_scheduler_get_stats(sched);
    /* Exactly one, not two: submit used to bump both the counter and the
     * snapshot, and get_stats() then copied the counter over it again. */
    check(st != NULL && st->total_submitted == 1,
          "one task is counted once, not twice");
    uvasync_scheduler_reset_stats(sched);
    st = uvasync_scheduler_get_stats(sched);
    check(st != NULL && st->total_submitted == 0,
          "the reset survives the next read");
    pump(&loop, 10);
    uvasync_scheduler_destroy(sched);
    pump(&loop, 30);
    uvasync_context_destroy(ctx);
    pump(&loop, 10);
    close_loop(&loop);
}

/* A14: wait_all() returned failure for a task that had already finished.
 * UV_RUN_ONCE returns 0 on the turn that runs the last completion callbacks,
 * and the loop broke on that before re-checking the counters. */
static void test_wait_all_after_last_turn(void) {
    printf("[A14] wait_all sees a task completed in the last turn\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 2);
    check(sched != NULL, "scheduler created");
    if (!sched) { uvasync_context_destroy(ctx); uv_loop_close(&loop); return; }
    int ran = 0;
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    check(uvasync_submit(sched, slow_task, &ran, p) == UVASYNC_OK, "submit");
    check(uvasync_scheduler_wait_all(sched, 5000) == UVASYNC_OK,
          "wait_all reports success for a task that ran to completion");
    check(ran == 1, "the task ran");
    uvrpc_promise_destroy(p);
    pump(&loop, 10);
    uvasync_scheduler_destroy(sched);
    pump(&loop, 30);
    uvasync_context_destroy(ctx);
    pump(&loop, 10);
    close_loop(&loop);
}

/* A12: submit_batch_and_wait() had the same dangling-result bug as the single
 * call wrapper: pointers into promises that were destroyed before returning. */
static void test_batch_result_lifetime(void) {
    printf("[A12] batch result lifetime\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 1);
    uvasync_task_t tasks[2];
    tasks[0].fn = simple_task;
    tasks[0].data = NULL;
    tasks[1].fn = simple_task;
    tasks[1].data = NULL;
    /* Keep the loop referenced while wait_all() runs; with only unref'd async
     * handles uv_run() can report "nothing left" before both tasks settle. */
    uv_timer_t keepalive;
    uv_timer_init(&loop, &keepalive);
    uv_timer_start(&keepalive, timer_noop, 10, 10);

    uint8_t** results = NULL;
    size_t* sizes = NULL;
    int rc = uvasync_submit_batch_and_wait(sched, tasks, 2, &results, &sizes, 2000);
    uv_timer_stop(&keepalive);
    uv_close((uv_handle_t*)&keepalive, NULL);
    if (rc != UVASYNC_OK) printf("       batch rc=%d\n", rc);
    check(rc == UVASYNC_OK, "batch_and_wait succeeded");
    if (rc == UVASYNC_OK && results && sizes) {
        check(results[0] && results[0][0] == 7 && results[1] && results[1][0] == 7,
              "batch result bytes outlive their promises");
        uvrpc_free(results[0]);
        uvrpc_free(results[1]);
    }
    uvrpc_free(results);
    uvrpc_free(sizes);
    uvasync_scheduler_destroy(sched);
    pump(&loop, 40);
    uvasync_context_destroy(ctx);
    close_loop(&loop);
}

/* A5: semaphore_release() ref'd its handle and never unref'd it. */
static void test_semaphore_no_permanent_ref(void) {
    printf("[A5] semaphore handle does not pin the loop\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 1);
    uvrpc_promise_t* p1 = uvrpc_promise_create(&loop);
    uvrpc_promise_t* p2 = uvrpc_promise_create(&loop);
    uvasync_submit(sched, simple_task, NULL, p1);
    uvasync_submit(sched, simple_task, NULL, p2);
    pump(&loop, 40);
    uvrpc_promise_destroy(p1);
    uvrpc_promise_destroy(p2);
    pump(&loop, 40);
    /* Check while the scheduler is still alive: its semaphore handle used to
     * stay uv_ref'd after waking the waiter, pinning an otherwise idle loop. */
    check(uv_loop_alive(&loop) == 0, "loop has no referenced handles left");
    uvasync_scheduler_destroy(sched);
    pump(&loop, 40);
    uvasync_context_destroy(ctx);
    pump(&loop, 10);
    close_loop(&loop);
}

/* A6: a synchronous refusal used to be ignored, leaving all() to report OK
 * with every result NULL. */
static void test_all_sync_refusal(void) {
    printf("[A6] all() with an unconnected client\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    int port = acceptance_free_port();
    char addr[64];
    snprintf(addr, sizeof(addr), "tcp://127.0.0.1:%d", port);
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, addr);
    uvrpc_config_set_transport(cfg, UVBUS_TRANSPORT_TCP);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    const char* methods[1] = {"x"};
    const uint8_t* params[1] = {NULL};
    size_t sizes[1] = {0};
    uvrpc_async_result_t** results = NULL;
    check(uvrpc_async_all(ctx, &client, methods, params, sizes, &results, 1, 0) ==
          UVRPC_ERROR_NOT_CONNECTED, "synchronous refusal is reported");
    check(results == NULL, "no result array on failure");
    uvrpc_client_free(client);
    uvrpc_async_ctx_free(ctx);
    close_loop(&loop);
}

/* A7: Promise.all must order results by input position, not by callback order. */
static void test_promise_all_order(void) {
    printf("[A7] promise_all input order\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_promise_t* a = uvrpc_promise_create(&loop);
    uvrpc_promise_t* b = uvrpc_promise_create(&loop);
    uvrpc_promise_t* combined = uvrpc_promise_create(&loop);
    uvrpc_promise_t* promises[2] = {b, a};

    check(uvrpc_promise_all(promises, 2, combined, &loop) == UVRPC_OK, "promise_all");
    uvrpc_promise_resolve(a, (const uint8_t*)"aa", 2);
    uvrpc_promise_resolve(b, (const uint8_t*)"bbb", 3);
    check(uvrpc_promise_wait(combined) == UVRPC_OK, "combined settled");

    uint8_t* result = NULL;
    size_t size = 0;
    check(uvrpc_promise_get_result(combined, &result, &size) == UVRPC_OK,
          "combined result");
    if (result && size >= sizeof(int)) {
        const uint8_t* cursor = result + sizeof(int);
        char joined[16] = {0};
        int at = 0;
        for (int i = 0; i < 2 && cursor + sizeof(size_t) <= result + size; i++) {
            size_t n = 0;
            memcpy(&n, cursor, sizeof(n));
            cursor += sizeof(n);
            if (cursor + n > result + size) break;
            for (size_t j = 0; j < n && at < 15; j++) joined[at++] = (char)cursor[j];
            cursor += n;
        }
        check(strcmp(joined, "bbbaa") == 0, "results follow the input array order");
    } else {
        check(0, "combined result bytes");
    }

    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
    uvrpc_promise_destroy(combined);
    pump(&loop, 10);
    close_loop(&loop);
}

/* A8: completed_index was written without checking the pointer. */
static void test_any_null_index(void) {
    printf("[A8] any() with NULL completed_index\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    uvrpc_client_t* client = NULL;
    const char* methods[1] = {"x"};
    const uint8_t* params[1] = {NULL};
    size_t sizes[1] = {0};
    uvrpc_async_result_t* result = NULL;
    check(uvrpc_async_any(ctx, &client, methods, params, sizes, &result,
                          NULL, 1, 10) == UVRPC_ERROR_INVALID_PARAM,
          "NULL completed_index rejected");
    uvrpc_async_ctx_free(ctx);
    close_loop(&loop);
}

/* A10: a server that answers the same call twice.
 *
 * The client releases the pending slot after the first final answer, so the
 * duplicate never reaches the combinator today -- this does NOT pin its
 * duplicate-answer branch (verified with a marker in that branch). What it
 * guards is the observable result: all() still gets every slot's real answer
 * and keeps the first payload, even if the release timing ever changes and the
 * extra frame does reach the slot. */
static void double_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    static const uint8_t first[] = "first";
    static const uint8_t second[] = "second";
    uvrpc_request_send_response(req, UVRPC_OK, first, sizeof(first));
    uvrpc_request_send_response(req, UVRPC_OK, second, sizeof(second));
    uvrpc_request_free(req);
}

static void test_duplicate_answer_does_not_complete_all(void) {
    printf("[A10] a duplicate answer does not complete all()\n");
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
    check(server != NULL, "server created");
    if (!server) { uv_loop_close(&loop); return; }
    uvrpc_server_register(server, "double", double_handler, NULL);
    uvrpc_server_register(server, "silent", silent_handler, &loop);
    uvrpc_server_start(server);
    pump(&loop, 10);

    uvrpc_config_t* ccfg = uvrpc_config_new();
    uvrpc_config_set_loop(ccfg, &loop);
    uvrpc_config_set_address(ccfg, addr);
    uvrpc_config_set_transport(ccfg, UVBUS_TRANSPORT_TCP);
    uvrpc_client_t* client = uvrpc_client_create(ccfg);
    uvrpc_config_free(ccfg);
    check(client != NULL, "client created");
    if (!client) { uvrpc_server_free(server); uv_loop_close(&loop); return; }
    uvrpc_client_connect(client);
    pump(&loop, 30);

    uvrpc_async_ctx_t* actx = uvrpc_async_ctx_new(&loop);
    check(uvrpc_async_exec(actx, 1000) == UVRPC_OK, "async block");

    uvrpc_client_t* clients[2] = {client, client};
    const char* methods[2] = {"double", "silent"};
    const uint8_t* params[2] = {NULL, NULL};
    size_t sizes[2] = {0, 0};
    uvrpc_async_result_t** results = NULL;
    int rc = uvrpc_async_all(actx, clients, methods, params, sizes, &results, 2, 1000);
    check(rc == UVRPC_OK, "all() completed");
    check(results != NULL && results[0] != NULL && results[1] != NULL,
          "both calls have an answer");
    if (results && results[0] && results[0]->result) {
        check(results[0]->result_size == sizeof("first") &&
              memcmp(results[0]->result, "first", sizeof("first")) == 0,
              "the first answer is the one kept");
    }

    /* The second participant may still answer after all() gave up early; let
     * that land before the client goes away. */
    uint64_t until = uv_now(&loop) + 400;
    while (uv_now(&loop) < until) {
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_sleep(5);
    }

    if (results) {
        for (int i = 0; i < 2; i++) uvrpc_async_result_free(results[i]);
        uvrpc_free(results);
    }
    uvrpc_async_ctx_free(actx);
    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    close_loop(&loop);
}

int main(void) {
    test_permit_promise();
    test_timeout_is_per_call();
    test_late_response_does_not_answer_next_await();
    test_late_response_after_ctx_free();
    test_submit_and_wait();
    test_batch_result_lifetime();
    test_concurrency_limit_readback();
    test_wait_all_after_last_turn();
    test_reset_stats();
    test_scheduler_without_stats();
    test_semaphore_no_permanent_ref();
    test_all_sync_refusal();
    test_promise_all_order();
    test_any_null_index();
    test_duplicate_answer_does_not_complete_all();

    if (failures == 0) {
        printf("review async regressions: OK\n");
        return 0;
    }
    printf("review async regressions: %d failure(s)\n", failures);
    return 1;
}
