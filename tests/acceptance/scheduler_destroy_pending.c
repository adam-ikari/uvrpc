/*
 * A task that settles after its scheduler was destroyed.
 *
 * uvasync_scheduler_destroy() does not wait for running tasks -- that is its
 * documented contract. A task's completion callback, though, runs on the
 * scheduler's own block: if the close callback released that block as soon as
 * the handle closed, the completion read freed memory. Valgrind is what sees
 * it; the plain run usually survives because the block is still mapped.
 *
 * The block is now kept by the waitgroup count (one per submitted task) and
 * released by whichever of the two sees the last task settle, so this must be
 * clean under valgrind and the loop must still close.
 *
 * Run: ctest -R scheduler_destroy_pending
 */

#include <stdio.h>

#include <uv.h>

#include "uvrpc.h"
#include "uvasync.h"
#include "uvrpc_primitives.h"

static uvrpc_promise_t* late_promise;
static int task_ran;

/* Does not settle its promise: it is settled after the scheduler is gone, on
 * purpose. */
static void stash_task(void* data, uvrpc_promise_t* promise) {
    (void)data;
    late_promise = promise;
    task_ran++;
}

int main(void) {
    uv_loop_t loop;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (uv_loop_init(&loop) != 0) {
        printf("FAIL: uv_loop_init\n");
        return 1;
    }

    uvasync_context_t* ctx = uvasync_context_create(&loop);
    uvasync_scheduler_t* scheduler = ctx ? uvasync_scheduler_create(ctx, 1) : NULL;
    uvrpc_promise_t* promise = uvrpc_promise_create(&loop);
    if (!ctx || !scheduler || !promise) {
        printf("FAIL: setup\n");
        if (promise) uvrpc_promise_destroy(promise);
        if (scheduler) uvasync_scheduler_destroy(scheduler);
        if (ctx) uvasync_context_destroy(ctx);
        uv_run(&loop, UV_RUN_NOWAIT);
        uv_loop_close(&loop);
        return 1;
    }

    if (uvasync_submit(scheduler, stash_task, NULL, promise) != UVASYNC_OK) {
        printf("FAIL: submit\n");
        return 1;
    }
    for (int i = 0; i < 50 && !task_ran; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    if (!task_ran) {
        printf("FAIL: the task never ran\n");
        return 1;
    }

    /* Destroy does not wait; the task is still "running" from its point of
     * view because its promise has not settled. */
    uvasync_scheduler_destroy(scheduler);
    for (int i = 0; i < 50; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }

    /* Settle it now: the completion callback runs on the destroyed
     * scheduler's block. */
    uvrpc_promise_resolve(late_promise, (const uint8_t*)"x", 1);
    for (int i = 0; i < 50; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }

    uvrpc_promise_destroy(promise);
    for (int i = 0; i < 50; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    uvasync_context_destroy(ctx);

    if (uv_loop_close(&loop) != 0) {
        printf("FAIL: uv_loop_close did not return 0 -- a handle was never closed\n");
        return 1;
    }
    printf("scheduler destroy with a pending task: OK\n");
    return 0;
}
