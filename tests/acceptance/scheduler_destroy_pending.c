/*
 * Tasks that outlive their scheduler.
 *
 * uvasync_scheduler_destroy() does not wait for running tasks -- that is its
 * documented contract. Two things can be outstanding at that moment, and both
 * used to read or leak the scheduler's block:
 *
 *   1. a running task that settles later: its completion callback runs on the
 *      block, so releasing the block in the close callback was a
 *      use-after-free;
 *   2. a task still queued for a permit: its permit promise kept an open
 *      handle, so the loop could never close and the block was never
 *      released.
 *
 * Valgrind is what sees (1): the plain run usually survives because the block
 * is still mapped. (2) is visible even plainly -- uv_loop_close() fails.
 *
 * Run: ctest -R scheduler_destroy_pending
 */

#include <stdio.h>

#include <uv.h>

#include "uvrpc.h"
#include "uvasync.h"
#include "uvrpc_primitives.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* Case 1: the running task settles after destroy. */
static uvrpc_promise_t* late_promise;
static int stash_ran;

/* Does not settle its promise: it is settled after the scheduler is gone, on
 * purpose. */
static void stash_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    late_promise = promise;
    stash_ran++;
}

static void late_settle_case(uv_loop_t* loop) {
    uvasync_context_t* ctx = uvasync_context_create(loop);
    uvasync_scheduler_t* scheduler = ctx ? uvasync_scheduler_create(ctx, 1) : NULL;
    uvrpc_promise_t* promise = uvrpc_promise_create(loop);
    check(ctx != NULL && scheduler != NULL && promise != NULL, "case 1 setup");
    if (!ctx || !scheduler || !promise) {
        return;
    }

    check(uvasync_submit(scheduler, stash_task, NULL, promise) == UVASYNC_OK,
          "case 1 submit");
    stash_ran = 0;
    for (int i = 0; i < 50 && !stash_ran; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
    check(stash_ran == 1, "case 1 task ran");

    /* Destroy does not wait; the task is still outstanding from its point of
     * view because its promise has not settled. */
    uvasync_scheduler_destroy(scheduler);
    for (int i = 0; i < 50; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }

    /* Settle it now: the completion callback runs on the destroyed
     * scheduler's block. */
    uvrpc_promise_resolve(late_promise, (const uint8_t*)"x", 1);
    for (int i = 0; i < 50; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }

    uvrpc_promise_destroy(promise);
    for (int i = 0; i < 50; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
    uvasync_context_destroy(ctx);
}

/* Case 2: a task is still queued for a permit when destroy runs. */
static int holder_ran;
static int queued_ran;

static void hold_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    (void)promise;  /* keeps the only permit */
    holder_ran++;
}

static void queued_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    (void)promise;
    queued_ran++;
}

static void queued_case(uv_loop_t* loop) {
    uvasync_context_t* ctx = uvasync_context_create(loop);
    uvasync_scheduler_t* scheduler = ctx ? uvasync_scheduler_create(ctx, 1) : NULL;
    uvrpc_promise_t* holder_promise = uvrpc_promise_create(loop);
    uvrpc_promise_t* queued_promise = uvrpc_promise_create(loop);
    check(ctx != NULL && scheduler != NULL && holder_promise != NULL && queued_promise != NULL,
          "case 2 setup");
    if (!ctx || !scheduler || !holder_promise || !queued_promise) {
        return;
    }

    holder_ran = 0;
    queued_ran = 0;
    check(uvasync_submit(scheduler, hold_task, NULL, holder_promise) == UVASYNC_OK,
          "case 2 submit holder");
    for (int i = 0; i < 50 && !holder_ran; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
    check(holder_ran == 1, "case 2 holder ran and took the permit");

    check(uvasync_submit(scheduler, queued_task, NULL, queued_promise) == UVASYNC_OK,
          "case 2 submit queued");
    check(uvasync_scheduler_get_pending_count(scheduler) == 1,
          "case 2 the second task is queued");

    uvasync_scheduler_destroy(scheduler);
    for (int i = 0; i < 50; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }

    /* Settling the holder is what lets the block go: the queued task was
     * reaped by destroy. */
    uvrpc_promise_resolve(holder_promise, (const uint8_t*)"x", 1);
    for (int i = 0; i < 50; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
    check(queued_ran == 0, "case 2 the queued task never ran");

    uvrpc_promise_destroy(holder_promise);
    uvrpc_promise_destroy(queued_promise);
    for (int i = 0; i < 50; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
    }
    uvasync_context_destroy(ctx);
}

int main(void) {
    uv_loop_t loop;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        return 1;
    }

    late_settle_case(&loop);
    queued_case(&loop);

    if (uv_loop_close(&loop) != 0) {
        printf("FAIL: uv_loop_close did not return 0 -- a handle was never closed\n");
        failures++;
    }
    if (failures) {
        printf("scheduler destroy with pending tasks: %d failure(s)\n", failures);
        return 1;
    }
    printf("scheduler destroy with pending tasks: OK\n");
    return 0;
}
