/**
 * @file uvasync.c
 * @brief UVRPC Async Concurrency Control Abstraction Implementation
 * 
 * Implementation of uvasync async concurrency control abstraction.
 * Provides unified interface for managing concurrent async operations.
 * 
 * @author UVRPC Team
 * @date 2026
 * @version 1.0
 */

#include "uvasync.h"
#include "../include/uvrpc_allocator.h"
#include "uvrpc_semaphore_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h> /* offsetof */
#include <time.h>

/* Memory allocation macros */
#define UVASYNC_MALLOC(size) uvrpc_alloc(size)
#define UVASYNC_FREE(ptr) uvrpc_free(ptr)

/* Permit count used for "unlimited" (a limit of 0). It is a ceiling, not a
 * promise: the scheduler still releases one permit per finished task. */
#define UVASYNC_UNLIMITED_PERMITS 1000000

/* ============================================================================
 * Async Context Implementation
 * ============================================================================ */

uvasync_context_t* uvasync_context_create_new(void) {
    uvasync_context_t* ctx = (uvasync_context_t*)UVASYNC_MALLOC(sizeof(uvasync_context_t));
    if (!ctx) {
        return NULL;
    }
    
    /* Create new event loop */
    uv_loop_t* loop = (uv_loop_t*)UVASYNC_MALLOC(sizeof(uv_loop_t));
    if (!loop) {
        UVASYNC_FREE(ctx);
        return NULL;
    }
    
    int ret = uv_loop_init(loop);
    if (ret != 0) {
        UVASYNC_FREE(loop);
        UVASYNC_FREE(ctx);
        return NULL;
    }
    
    /* Initialize context */
    ctx->loop = loop;
    ctx->owns_loop = 1;
    ctx->user_data = NULL;
    
    return ctx;
}

uvasync_context_t* uvasync_context_create(uv_loop_t* loop) {
    if (!loop) {
        return NULL;
    }
    
    uvasync_context_t* ctx = (uvasync_context_t*)UVASYNC_MALLOC(sizeof(uvasync_context_t));
    if (!ctx) {
        return NULL;
    }
    
    /* Initialize context */
    ctx->loop = loop;
    ctx->owns_loop = 0;
    ctx->user_data = NULL;
    
    return ctx;
}

void uvasync_context_destroy(uvasync_context_t* ctx) {
    if (!ctx) {
        return;
    }

    /* If we own the loop, close and free it */
    if (ctx->owns_loop && ctx->loop) {
        /* Drain whatever is already pending -- NOWAIT, because this is a
         * teardown path and nothing here is waiting for a new event. DEFAULT
         * would block until the loop has no referenced handles left, so a
         * client the caller forgot to disconnect would hang the destructor. */
        uv_run(ctx->loop, UV_RUN_NOWAIT);

        /* Close the loop */
        int ret = uv_loop_close(ctx->loop);
        if (ret == UV_EBUSY) {
            /* Loop is still busy, run once more to process remaining handles */
            uv_run(ctx->loop, UV_RUN_NOWAIT);
            uv_loop_close(ctx->loop);
        }

        /* Free the loop */
        UVASYNC_FREE(ctx->loop);
    }

    /* Free the context */
    UVASYNC_FREE(ctx);
}

void uvasync_context_set_user_data(uvasync_context_t* ctx, void* user_data) {
    if (ctx) {
        ctx->user_data = user_data;
    }
}

void* uvasync_context_get_user_data(uvasync_context_t* ctx) {
    return ctx ? ctx->user_data : NULL;
}

/* ============================================================================
 * Task Execution Context
 * ============================================================================ */

typedef struct task_context {
    uvasync_task_fn_t fn;
    void* data;
    uvrpc_promise_t* promise;
    uvasync_scheduler_t* scheduler;
    uint64_t submit_time_ms;
    /* A caller may install its own callback on the result promise before the
     * permit fires (uvasync_submit_and_wait() does). Keep it and call it after
     * the scheduler's bookkeeping instead of overwriting it. */
    uvrpc_promise_callback_t previous_callback;
    void* previous_data;
    /* The permit this task is queued for, and whether it has been granted.
     * uvasync_submit_and_wait() needs both when it gives up: before the
     * grant it can cancel the queue entry, after it the task owns the
     * promise until it completes. */
    uvrpc_promise_t* permit_promise;
    int permit_acquired;
    int abandoned;
    /* Where a batch waiter stores this context, so a task that completes can
     * clear its own slot. A timeout must not abandon a context that is
     * already gone. NULL when the submitter did not ask to track it. */
    struct task_context** owner_slot;
} task_context_t;

/* Forward declaration */
static void on_task_permit_acquired(uvrpc_promise_t* permit_promise, void* user_data);
static void on_task_complete(uvrpc_promise_t* result_promise, void* user_data);

/* ============================================================================
 * Async Scheduler Implementation
 * ============================================================================ */

/* The semaphore's uv_async_t is embedded in this block, and uv_close() only
 * *queues* the close: libuv goes on pointing at the handle until a later loop
 * turn actually runs it. Destroying the scheduler used to hand the block
 * straight back, so every subsequent uv_run() read handles inside memory that
 * belonged to nobody -- 51 invalid accesses on one client/loop cycle, on all
 * three transports, with nothing observable going wrong: the block is normally
 * still mapped and unclaimed, so the reads land on stale-but-readable memory.
 * This is the same shape as a promise outliving its own handle, and it fired on
 * every uvrpc_client_free() rather than on an edge case.
 *
 * The obvious repair -- drain the loop before freeing -- does not work, for
 * two reasons that are worth writing down because both were tried:
 *
 *   uv_run() skips its entire body while loop->stop_flag != 0 and only clears
 *   the flag on the way out. uvrpc_await() leaves that flag set via uv_stop(),
 *   so the drain would be a silent no-op in exactly the situation that needs
 *   it; and where the flag *was* clear, running the loop from inside
 *   client_destroy() also drives uvbus's own queued closes before uvbus_free()
 *   has run, re-entering a teardown halfway through.
 *
 * So the block outlives its close instead: the close callback releases it.
 * (The waitgroup used to embed a second handle; it has none any more, nothing
 * ever signalled it.)
 */
static void scheduler_release(uvasync_scheduler_t* scheduler) {
    if (!scheduler) {
        return;
    }
    if (scheduler->stats) {
        UVASYNC_FREE(scheduler->stats);
        scheduler->stats = NULL;
    }
    UVASYNC_FREE(scheduler);
}

/* The owner is recovered by offset rather than through handle->data: data
 * points at the semaphore, because semaphore_async_callback() reads it, and an
 * async event already signalled can dispatch between uv_close() and the close
 * running. Repointing data would hand that callback a scheduler where it
 * expects a semaphore. */
static void scheduler_semaphore_closed(uv_handle_t* handle) {
    uvasync_scheduler_t* scheduler = (uvasync_scheduler_t*)((char*)handle
        - offsetof(uvasync_scheduler_t, concurrency_limit.async_handle));
    scheduler->closing = 2;
    /* A task submitted before destroy() can settle after it: destroy does not
     * wait. Its completion still runs on this block, so the last task releases
     * it instead (on_task_complete). Only release here when none is left. */
    if (scheduler->waitgroup.count > 0) {
        return;
    }
    scheduler_release(scheduler);
}

/* Queue a close on the handle embedded in this block, carrying the callback
 * that releases the block. uvasync.c is the only code that reaches this
 * member, and it never closes it twice. */
static void scheduler_close(uv_handle_t* handle, uv_close_cb cb) {
    if (uv_is_closing(handle)) {
        return;
    }
    uv_close(handle, cb);
}

uvasync_scheduler_t* uvasync_scheduler_create(
    uvasync_context_t* ctx,
    int max_concurrency
) {
    if (!ctx || !ctx->loop) {
        return NULL;
    }
    
    uvasync_scheduler_t* scheduler = (uvasync_scheduler_t*)UVASYNC_MALLOC(sizeof(uvasync_scheduler_t));
    if (!scheduler) {
        return NULL;
    }
    
    memset(scheduler, 0, sizeof(uvasync_scheduler_t));
    scheduler->ctx = ctx;
    scheduler->active_tasks = 0;
    scheduler->submitted_tasks = 0;
    scheduler->completed_tasks = 0;
    scheduler->failed_tasks = 0;
    
    /* Initialize semaphore for concurrency control */
    int ret = uvrpc_semaphore_init(&scheduler->concurrency_limit, ctx->loop, 
                                     max_concurrency > 0 ? max_concurrency
                                                         : UVASYNC_UNLIMITED_PERMITS);
    if (ret != UVRPC_OK) {
        UVASYNC_FREE(scheduler);
        return NULL;
    }
    /* The semaphore only tracks free permits from here on, so remember what
     * was asked for. 0 means unlimited, same as the semaphore value. */
    scheduler->concurrency_limit_value = max_concurrency > 0 ? max_concurrency : 0;
    
    /* Initialize statistics */
    scheduler->stats = (uvasync_stats_t*)UVASYNC_MALLOC(sizeof(uvasync_stats_t));
    if (scheduler->stats) {
        memset(scheduler->stats, 0, sizeof(uvasync_stats_t));
    }
    
    return scheduler;
}

/* Teardown for a task still queued for a permit when the scheduler is
 * destroyed: it never ran, so its permit promise is all that is left of it.
 * The result promise belongs to the submitter and its callback was never
 * installed, so it is left alone. Accounting the task lets the waitgroup reach
 * zero, which is what lets the block be released. */
static void release_queued_task(uvrpc_promise_t* permit_promise, void* ctx) {
    uvasync_scheduler_t* scheduler = (uvasync_scheduler_t*)ctx;
    task_context_t* task_ctx = (task_context_t*)permit_promise->callback_data;

    uvrpc_promise_destroy(permit_promise);
    uvrpc_waitgroup_done(&scheduler->waitgroup);
    UVASYNC_FREE(task_ctx);
}

void uvasync_scheduler_destroy(uvasync_scheduler_t* scheduler) {
    if (!scheduler) {
        return;
    }

    /* Let whatever is already queued run. NOWAIT: this is teardown, and DEFAULT
     * would block until nothing on the loop is referenced any more. */
    int active = scheduler->active_tasks;
    if (active > 0) {
        uv_run(scheduler->ctx->loop, UV_RUN_NOWAIT);
    }

    /* Statistics hold no handle, so they go now: scheduler_release() only runs
     * once a close has completed, which needs a loop turn this function
     * deliberately does not take. */
    if (scheduler->stats) {
        UVASYNC_FREE(scheduler->stats);
        scheduler->stats = NULL;
    }

    /* From here the block is released by whoever sees the last task settle:
     * see closing in the struct and the two release sites. */
    scheduler->closing = 1;

    /* Queue the close first, so it carries the callback that releases this
     * block. uvrpc_semaphore_cleanup() below queues with a NULL callback and
     * guards on uv_is_closing(), so it finds the handle already closing and
     * skips its own uv_close() -- while the bookkeeping that still has to
     * happen runs as usual: the semaphore's waiters are separate heap blocks. */
    scheduler_close((uv_handle_t*)&scheduler->concurrency_limit.async_handle,
                    scheduler_semaphore_closed);

    /* Cleanup semaphore. Queued tasks are handed back to us: their permit
     * promises would otherwise keep an open handle and the block could never
     * be released. */
    uvrpc_semaphore_cleanup_with(&scheduler->concurrency_limit,
                                 release_queued_task, scheduler);

    /* Deliberately not freed here. The handle lives inside this block and the
     * close is only queued, so freeing it now would hand libuv back a pointer
     * into memory it is still going to walk -- which is what this used to do.
     * scheduler_release() gives the block back once the close has run, and
     * callers do turn their loop over afterwards: uvrpc_client_free() is
     * always followed by one, and that following turn was exactly where the
     * freed block was being read.
     *
     * Should the close not be queueable, the block would never be released.
     * This member is reachable only from this file, which does not close it
     * ahead of this point, so that state does not arise -- and freeing here
     * regardless would only reinstate the use-after-free. */
}

/* Get current time in milliseconds */
static uint64_t get_time_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Once destroy() has run and its close completed, the waitgroup count is this
 * block's refcount: every path that settles a task has to try to release it,
 * or the last one leaves the block behind. */
static void scheduler_release_if_settled(uvasync_scheduler_t* scheduler) {
    if (scheduler->closing == 2 && scheduler->waitgroup.count == 0) {
        scheduler_release(scheduler);
    }
}

static void on_task_permit_acquired(uvrpc_promise_t* permit_promise, void* user_data) {
    task_context_t* task_ctx = (task_context_t*)user_data;

    /* The waiter that submitted this task has already returned. The permit was
     * granted anyway, so hand it back and settle the books without running
     * fn(): its data belongs to a caller that has every right to have freed it
     * once the wait reported a timeout. */
    if (task_ctx->abandoned) {
        uvasync_scheduler_t* scheduler = task_ctx->scheduler;
        uvrpc_semaphore_release(&task_ctx->scheduler->concurrency_limit);
        uvrpc_waitgroup_done(&task_ctx->scheduler->waitgroup);
        ++task_ctx->scheduler->failed_tasks;
        uvrpc_promise_destroy(task_ctx->promise);
        uvrpc_promise_destroy(permit_promise);
        if (task_ctx->owner_slot) {
            *task_ctx->owner_slot = NULL;
        }
        UVASYNC_FREE(task_ctx);
        /* Same refcount as on_task_complete: this settled the last task. */
        scheduler_release_if_settled(scheduler);
        return;
    }
    task_ctx->permit_acquired = 1;

    /* Increment active tasks counter */
    ++task_ctx->scheduler->active_tasks;

    /* Update peak concurrency and wait time. The stats block is optional
     * (create() returns a scheduler even when its allocation failed), so a
     * missing one must skip the accounting, not dereference NULL. */
    uint64_t now = get_time_ms();
    uint64_t wait_time = now - task_ctx->submit_time_ms;
    if (task_ctx->scheduler->stats) {
        int current_active = task_ctx->scheduler->active_tasks;
        if ((uint64_t)current_active >
            task_ctx->scheduler->stats->peak_concurrency) {
            task_ctx->scheduler->stats->peak_concurrency = current_active;
        }
        task_ctx->scheduler->stats->total_wait_time_ms += wait_time;
    }
    
    /* Keep any callback the caller put on the result promise; the permit
     * callback used to overwrite it, which lost submit_and_wait()'s wakeup. */
    task_ctx->previous_callback = task_ctx->promise->callback;
    task_ctx->previous_data = task_ctx->promise->callback_data;
    uvrpc_promise_set_callback(task_ctx->promise, on_task_complete, task_ctx);
    
    /* Execute task */
    task_ctx->fn(task_ctx->data, task_ctx->promise);
    
    /* Release the permit promise through its own close callback. Freeing it
     * here ran while libuv was still inside this very promise's async callback,
     * so both the callback's tail and libuv's handle walk read freed memory.
     * destroy() releases the payload now and frees the struct only after the
     * queued uv_close has completed. */
    uvrpc_promise_destroy(permit_promise);
}

static void on_task_complete(uvrpc_promise_t* result_promise, void* user_data) {
    task_context_t* task_ctx = (task_context_t*)user_data;
    uvasync_scheduler_t* scheduler = task_ctx->scheduler;
    
    /* Update statistics (the block is optional, see on_task_permit_acquired) */
    uint64_t now = get_time_ms();
    uint64_t duration = now - task_ctx->submit_time_ms;
    if (task_ctx->scheduler->stats) {
        double total_duration = task_ctx->scheduler->stats->avg_task_duration_ms *
                               task_ctx->scheduler->stats->total_completed;
        total_duration += duration;
        task_ctx->scheduler->stats->total_completed++;
        task_ctx->scheduler->stats->avg_task_duration_ms =
            total_duration / task_ctx->scheduler->stats->total_completed;
    }
    
    /* Decrement active tasks counter */
    --task_ctx->scheduler->active_tasks;

    /* Release semaphore permit */
    uvrpc_semaphore_release(&task_ctx->scheduler->concurrency_limit);

    /* Signal waitgroup */
    uvrpc_waitgroup_done(&task_ctx->scheduler->waitgroup);

    /* Update completed/failed counters */
    if (uvrpc_promise_is_rejected(result_promise)) {
        ++task_ctx->scheduler->failed_tasks;
    } else {
        ++task_ctx->scheduler->completed_tasks;
    }
    
    /* Notify the caller's callback before the context goes away. An abandoned
     * task has no caller left: its wait already returned and may have released
     * the stack the callback pointed at. The promise is ours to release then,
     * and this callback is the last thing that will ever touch it. */
    if (task_ctx->abandoned) {
        uvrpc_promise_destroy(result_promise);
    } else if (task_ctx->previous_callback) {
        task_ctx->previous_callback(result_promise, task_ctx->previous_data);
    }

    /* A waiter may still hold a slot pointing here; it must not see a context
     * that has already been released. */
    if (task_ctx->owner_slot) {
        *task_ctx->owner_slot = NULL;
    }

    /* Cleanup task context */
    UVASYNC_FREE(task_ctx);

    /* destroy() already ran and its close completed: this was the last task,
     * so the block goes now -- the close callback left it for us. */
    scheduler_release_if_settled(scheduler);
}

/* Shared body of submit(): the public entry point drops the task context,
 * while uvasync_submit_and_wait() keeps it to be able to give the task up on
 * timeout. */
static int submit_task(
    uvasync_scheduler_t* scheduler,
    uvasync_task_fn_t fn,
    void* data,
    uvrpc_promise_t* promise,
    task_context_t** out_ctx
) {
    if (!scheduler || !fn || !promise) {
        return UVASYNC_ERROR_INVALID_PARAM;
    }
    
    /* Create task context */
    task_context_t* task_ctx = (task_context_t*)UVASYNC_MALLOC(sizeof(task_context_t));
    if (!task_ctx) {
        return UVASYNC_ERROR_NO_MEMORY;
    }
    
    task_ctx->fn = fn;
    task_ctx->data = data;
    task_ctx->promise = promise;
    task_ctx->scheduler = scheduler;
    task_ctx->submit_time_ms = get_time_ms();
    task_ctx->previous_callback = NULL;
    task_ctx->previous_data = NULL;
    task_ctx->permit_promise = NULL;
    task_ctx->permit_acquired = 0;
    task_ctx->abandoned = 0;
    task_ctx->owner_slot = NULL;
    
    /* Acquire permit through semaphore */
    uvrpc_promise_t* permit_promise = (uvrpc_promise_t*)UVASYNC_MALLOC(sizeof(uvrpc_promise_t));
    if (!permit_promise) {
        UVASYNC_FREE(task_ctx);
        return UVASYNC_ERROR_NO_MEMORY;
    }

    int ret = uvrpc_promise_init(permit_promise, scheduler->ctx->loop);
    if (ret != UVRPC_OK) {
        UVASYNC_FREE(permit_promise);
        UVASYNC_FREE(task_ctx);
        return ret;
    }
    task_ctx->permit_promise = permit_promise;

    uvrpc_promise_set_callback(permit_promise, on_task_permit_acquired, task_ctx);

    ret = uvrpc_semaphore_acquire_async(&scheduler->concurrency_limit, permit_promise);
    if (ret != UVRPC_OK) {
        uvrpc_promise_destroy(permit_promise);
        UVASYNC_FREE(task_ctx);
        return ret;
    }

    /* Account the task only once it is really in the scheduler. Counting it
     * before the allocations above left waitgroup and submitted elevated on
     * every failure path, so wait_all() could never reach its success state. */
    uvrpc_waitgroup_add(&scheduler->waitgroup, 1);
    ++scheduler->submitted_tasks;
    /* stats->total_submitted is not bumped here: uvasync_scheduler_get_stats()
     * copies submitted_tasks into it on every read, so incrementing both
     * counted each task twice in the snapshot (and reset_stats() could not
     * clear it either). One source of truth, refreshed on read. */

    task_ctx->owner_slot = out_ctx;
    if (out_ctx) {
        *out_ctx = task_ctx;
    }
    return UVASYNC_OK;
}

int uvasync_submit(
    uvasync_scheduler_t* scheduler,
    uvasync_task_fn_t fn,
    void* data,
    uvrpc_promise_t* promise
) {
    return submit_task(scheduler, fn, data, promise, NULL);
}

int uvasync_submit_batch(
    uvasync_scheduler_t* scheduler,
    uvasync_task_t* tasks,
    int count,
    uvrpc_promise_t** promises
) {
    if (!scheduler || !tasks || !promises || count <= 0) {
        return UVASYNC_ERROR_INVALID_PARAM;
    }

    int success_count = 0;
    int ret;

    for (int i = 0; i < count; i++) {
        ret = uvasync_submit(scheduler, tasks[i].fn, tasks[i].data, promises[i]);
        if (ret == UVASYNC_OK) {
            success_count++;
        }
    }

    return (success_count == count) ? UVASYNC_OK : UVASYNC_ERROR;
}

int uvasync_scheduler_set_concurrency(
    uvasync_scheduler_t* scheduler,
    int max_concurrency
) {
    if (!scheduler) {
        return UVASYNC_ERROR_INVALID_PARAM;
    }
    if (max_concurrency < 0) {
        return UVASYNC_ERROR_SCHEDULER_CONCURRENCY_INVALID;
    }

    /* Resize the semaphore itself, not just the remembered value: the limit is
     * enforced by the permits, so a change that did not touch them only
     * changed what get_concurrency_limit() reported. In-flight permits are
     * derived from the old limit minus what is free now, which also counts a
     * task that acquired its permit but whose callback has not run yet. */
    int old_limit = scheduler->concurrency_limit_value > 0
                        ? scheduler->concurrency_limit_value
                        : UVASYNC_UNLIMITED_PERMITS;
    int in_flight = old_limit -
                    uvrpc_semaphore_get_available(&scheduler->concurrency_limit);
    int new_limit = max_concurrency > 0 ? max_concurrency
                                       : UVASYNC_UNLIMITED_PERMITS;
    uvrpc_semaphore_set_permits(&scheduler->concurrency_limit,
                               new_limit - in_flight);

    scheduler->concurrency_limit_value = max_concurrency;
    return UVASYNC_OK;
}

int uvasync_scheduler_get_concurrency_limit(uvasync_scheduler_t* scheduler) {
    if (!scheduler) {
        return 0;
    }

    /* The configured limit, not the free permits: the semaphore hands one
     * out per running task, so reading it made the limit look like it shrank
     * exactly while the scheduler was busy. */
    return scheduler->concurrency_limit_value;
}

int uvasync_scheduler_get_active_count(uvasync_scheduler_t* scheduler) {
    if (!scheduler) {
        return 0;
    }
    
    return scheduler->active_tasks;
}

int uvasync_scheduler_get_pending_count(uvasync_scheduler_t* scheduler) {
    if (!scheduler) {
        return 0;
    }
    
    return uvrpc_semaphore_get_waiting_count(&scheduler->concurrency_limit);
}

int uvasync_scheduler_wait_all(
    uvasync_scheduler_t* scheduler,
    uint64_t timeout_ms
) {
    if (!scheduler) {
        return UVASYNC_ERROR_INVALID_PARAM;
    }

    /* Wait until all submitted tasks are completed */
    /* Note: We use a simple polling approach here. In production, use async callbacks. */

    /* Run event loop until timeout or all tasks complete */
    uint64_t start_time = get_time_ms();

    while (1) {
        uint64_t elapsed = get_time_ms() - start_time;
        if (timeout_ms > 0 && elapsed >= timeout_ms) {
            return UVASYNC_ERROR_WAIT_TIMEOUT;
        }

        /* Check if all tasks completed */
        int total = scheduler->submitted_tasks;
        int completed = scheduler->completed_tasks +
                        scheduler->failed_tasks;

        /* If no tasks submitted or all completed, return success */
        if (total == 0 || completed == total) {
            return UVASYNC_OK;
        }

        /* UV_RUN_ONCE, not DEFAULT: DEFAULT only returns once nothing on the
         * loop is referenced any more, so a single open client connection
         * turns this wait into a hang rather than a wait.
         *
         * The completion check is repeated after the turn instead of trusting
         * its return value: UV_RUN_ONCE can return 0 on the very turn that runs
         * the last completion callbacks, so breaking on ran == 0 reported
         * failure with the task already done. */
        uv_run(scheduler->ctx->loop, UV_RUN_ONCE);
        int total_now = scheduler->submitted_tasks;
        int done_now = scheduler->completed_tasks + scheduler->failed_tasks;
        if (total_now == 0 || done_now == total_now) {
            return UVASYNC_OK;
        }
        /* Nothing in flight and nothing left to run: the event that would
         * settle this wait cannot fire, so continuing is a busy loop. */
        if (scheduler->active_tasks == 0 &&
            uv_loop_alive(scheduler->ctx->loop) == 0) {
            break;
        }
    }

    return UVASYNC_ERROR;
}

const uvasync_stats_t* uvasync_scheduler_get_stats(uvasync_scheduler_t* scheduler) {
    if (!scheduler || !scheduler->stats) {
        return NULL;
    }
    
    /* Update live statistics */
    scheduler->stats->total_submitted = scheduler->submitted_tasks;
    scheduler->stats->total_completed = scheduler->completed_tasks;
    scheduler->stats->total_failed = scheduler->failed_tasks;
    /* No cancellation path exists, so total_cancelled is never incremented.
     * Say so instead of leaving readers to guess whether 0 means "none". */
    scheduler->stats->total_cancelled = 0;
    
    return scheduler->stats;
}

void uvasync_scheduler_reset_stats(uvasync_scheduler_t* scheduler) {
    if (scheduler && scheduler->stats) {
        memset(scheduler->stats, 0, sizeof(uvasync_stats_t));
        /* get_stats() copies the scheduler counters into the snapshot, so a
         * reset that cleared only the snapshot was undone by the next read:
         * totals kept counting from where they were. */
        scheduler->submitted_tasks = 0;
        scheduler->completed_tasks = 0;
        scheduler->failed_tasks = 0;
    }
}

/* ============================================================================
 * Convenience Functions Implementation
 * ============================================================================ */

/* Promise completion callback for uvasync_submit_and_wait: sets the done flag. */
static void on_task_done(uvrpc_promise_t* p, void* user_data) {
    (void)p;
    int* done_ptr = (int*)user_data;
    *done_ptr = 1;
}

/* Give up on a task whose waiter is returning.
 *
 * The task can still hold the result promise -- it may be queued for a permit
 * or have run with its completion callback still pending -- so the promise
 * must not simply be destroyed: the scheduler would wake later with a pointer
 * into freed memory, and the completion would call back into a stack frame
 * that no longer exists.
 *
 * If the task has not been admitted yet, its queue entry is removed and
 * everything is released right here. Otherwise the task is marked abandoned:
 * the permit callback (or the completion callback) settles the books, skips
 * fn(), and destroys the promise itself. */
static void abandon_task_wait(task_context_t* task_ctx) {
    uvasync_scheduler_t* scheduler = task_ctx->scheduler;

    if (!task_ctx->permit_acquired &&
        uvrpc_semaphore_cancel_wait(&scheduler->concurrency_limit,
                                    task_ctx->permit_promise) == UVRPC_OK) {
        uvrpc_waitgroup_done(&scheduler->waitgroup);
        ++scheduler->failed_tasks;
        uvrpc_promise_destroy(task_ctx->permit_promise);
        uvrpc_promise_destroy(task_ctx->promise);
        if (task_ctx->owner_slot) {
            *task_ctx->owner_slot = NULL;
        }
        UVASYNC_FREE(task_ctx);
        return;
    }

    /* Whoever asked to track this context is about to stop looking; a later
     * completion must not write into a slot that no longer exists. */
    task_ctx->owner_slot = NULL;
    task_ctx->abandoned = 1;
    if (task_ctx->permit_acquired) {
        /* on_task_complete is pending; its saved callback is the stack
         * pointer the caller of this wait is about to drop. */
        task_ctx->previous_callback = NULL;
        task_ctx->previous_data = NULL;
    } else {
        /* The permit callback is already queued. It will see the abandoned
         * flag; until then the result promise must not run the stack
         * callback either. */
        task_ctx->promise->callback = NULL;
        task_ctx->promise->callback_data = NULL;
    }
}

int uvasync_submit_and_wait(
    uvasync_scheduler_t* scheduler,
    uvasync_task_fn_t fn,
    void* data,
    uint8_t** result,
    size_t* result_size,
    uint64_t timeout_ms
) {
    if (!scheduler || !fn || !result || !result_size) {
        return UVASYNC_ERROR_INVALID_PARAM;
    }

    /* Create promise */
    uvrpc_promise_t* promise = uvrpc_promise_create(scheduler->ctx->loop);
    if (!promise) {
        return UVASYNC_ERROR_NO_MEMORY;
    }

    /* Submit task, keeping the context so a timeout can detach it safely. */
    task_context_t* task_ctx = NULL;
    int ret = submit_task(scheduler, fn, data, promise, &task_ctx);
    if (ret != UVASYNC_OK) {
        uvrpc_promise_destroy(promise);
        return ret;
    }

    /* Wait for completion */
    int done = 0;

    uvrpc_promise_set_callback(promise, on_task_done, (void*)&done);

    /* Run event loop until done or timeout */
    uint64_t start_time = get_time_ms();

    while (!done) {
        uint64_t elapsed = get_time_ms() - start_time;
        if (timeout_ms > 0 && elapsed >= timeout_ms) {
            abandon_task_wait(task_ctx);
            *result = NULL;
            *result_size = 0;
            return UVASYNC_ERROR_WAIT_TIMEOUT;
        }

        /* UV_RUN_ONCE returns after each batch of events so this condition can
         * be re-checked; DEFAULT would not return at all while a client
         * connection keeps the loop referenced. */
        int ran = uv_run(scheduler->ctx->loop, UV_RUN_ONCE);
        if (ran == 0) {
            break;
        }
    }

    /* The loop ran dry before the task settled: nothing will wake it unless
     * someone outside resolves it, so this wait has to let go the same way a
     * timeout does. */
    if (!done) {
        abandon_task_wait(task_ctx);
        *result = NULL;
        *result_size = 0;
        return UVASYNC_ERROR;
    }

    /* Copy the result out before the promise goes away. get_result() returns
     * a pointer into the promise's payload, so handing that pointer to the
     * caller and then destroying the promise left it dangling -- the demo
     * dereferenced it and ASan reported a heap-use-after-free. The caller owns
     * the copy and releases it with uvrpc_free(). */
    *result = NULL;
    *result_size = 0;
    if (uvrpc_promise_is_fulfilled(promise)) {
        uint8_t* payload = NULL;
        size_t payload_size = 0;
        ret = uvrpc_promise_get_result(promise, &payload, &payload_size);
        if (ret == UVASYNC_OK && payload && payload_size > 0) {
            uint8_t* copy = (uint8_t*)UVASYNC_MALLOC(payload_size);
            if (!copy) {
                ret = UVASYNC_ERROR_NO_MEMORY;
            } else {
                memcpy(copy, payload, payload_size);
                *result = copy;
                *result_size = payload_size;
            }
        }
    } else {
        ret = uvrpc_promise_get_error_code(promise);
        if (ret == UVASYNC_OK) {
            ret = UVASYNC_ERROR;
        }
    }

    uvrpc_promise_destroy(promise);
    return ret;
}

/* Release a promise the waiter is giving up on. While the task context is
 * alive the task owns the promise and knows how to detach it; only when the
 * task has already completed does the waiter release the promise itself. */
static void release_unwaited(uvrpc_promise_t* promise,
                             task_context_t* task_ctx) {
    if (task_ctx) {
        abandon_task_wait(task_ctx);
    } else {
        uvrpc_promise_destroy(promise);
    }
}

int uvasync_submit_batch_and_wait(
    uvasync_scheduler_t* scheduler,
    uvasync_task_t* tasks,
    int count,
    uint8_t*** results,
    size_t** result_sizes,
    uint64_t timeout_ms
) {
    if (!scheduler || !tasks || !results || !result_sizes || count <= 0) {
        return UVASYNC_ERROR_INVALID_PARAM;
    }

    /* Clear the outputs before anything can fail: on the error paths below
     * they would otherwise keep whatever the caller passed in. */
    *results = NULL;
    *result_sizes = NULL;

    /* Allocate promise array */
    uvrpc_promise_t** promises = (uvrpc_promise_t**)UVASYNC_MALLOC(sizeof(uvrpc_promise_t*) * count);
    if (!promises) {
        return UVASYNC_ERROR_NO_MEMORY;
    }

    /* One slot per task, so a timeout can tell a live task from a finished
     * one instead of destroying promises tasks still hold. */
    task_context_t** contexts =
        (task_context_t**)UVASYNC_MALLOC(sizeof(task_context_t*) * count);
    if (!contexts) {
        UVASYNC_FREE(promises);
        return UVASYNC_ERROR_NO_MEMORY;
    }

    /* Create promises */
    for (int i = 0; i < count; i++) {
        promises[i] = uvrpc_promise_create(scheduler->ctx->loop);
        contexts[i] = NULL;
        if (!promises[i]) {
            /* Cleanup created promises */
            for (int j = 0; j < i; j++) {
                uvrpc_promise_destroy(promises[j]);
            }
            UVASYNC_FREE(contexts);
            UVASYNC_FREE(promises);
            return UVASYNC_ERROR_NO_MEMORY;
        }
    }

    /* Submit one by one, keeping each task context. */
    int ret = UVASYNC_OK;
    for (int i = 0; i < count; i++) {
        ret = submit_task(scheduler, tasks[i].fn, tasks[i].data,
                          promises[i], &contexts[i]);
        if (ret != UVASYNC_OK) {
            break;
        }
    }
    if (ret != UVASYNC_OK) {
        for (int i = 0; i < count; i++) {
            release_unwaited(promises[i], contexts[i]);
        }
        UVASYNC_FREE(contexts);
        UVASYNC_FREE(promises);
        return ret;
    }
    
    /* Wait for all to complete */
    ret = uvasync_scheduler_wait_all(scheduler, timeout_ms);
    if (ret != UVASYNC_OK) {
        for (int i = 0; i < count; i++) {
            release_unwaited(promises[i], contexts[i]);
        }
        UVASYNC_FREE(contexts);
        UVASYNC_FREE(promises);
        return ret;
    }

    /* Every task completed, so every context slot was cleared by its
     * completion callback. */
    UVASYNC_FREE(contexts);

    /* Allocate result arrays */
    *results = (uint8_t**)UVASYNC_MALLOC(sizeof(uint8_t*) * count);
    *result_sizes = (size_t*)UVASYNC_MALLOC(sizeof(size_t) * count);

    if (!*results || !*result_sizes) {
        if (*results) UVASYNC_FREE(*results);
        if (*result_sizes) UVASYNC_FREE(*result_sizes);
        /* The entry path promises cleared outputs on every error: a caller
         * that releases them on failure would free these twice. */
        *results = NULL;
        *result_sizes = NULL;
        for (int i = 0; i < count; i++) {
            uvrpc_promise_destroy(promises[i]);
        }
        UVASYNC_FREE(promises);
        return UVASYNC_ERROR_NO_MEMORY;
    }
    
    /* Copy results before destroying the promises. The pointers returned by
     * get_result() belong to the promise payload, so returning them here would
     * hand the caller an array of dangling pointers. */
    int error_count = 0;
    for (int i = 0; i < count; i++) {
        (*results)[i] = NULL;
        (*result_sizes)[i] = 0;
        if (uvrpc_promise_is_fulfilled(promises[i])) {
            uint8_t* payload = NULL;
            size_t payload_size = 0;
            if (uvrpc_promise_get_result(promises[i], &payload, &payload_size) ==
                    UVASYNC_OK && payload && payload_size > 0) {
                uint8_t* copy = (uint8_t*)UVASYNC_MALLOC(payload_size);
                if (copy) {
                    memcpy(copy, payload, payload_size);
                    (*results)[i] = copy;
                    (*result_sizes)[i] = payload_size;
                } else {
                    error_count++;
                }
            }
        } else {
            error_count++;
        }
        uvrpc_promise_destroy(promises[i]);
    }
    
    UVASYNC_FREE(promises);

    if (error_count > 0) {
        /* The caller is told the batch failed, so it must not be left holding
         * a half-filled array it cannot interpret: release the copies that
         * did succeed and clear the outputs, as the entry path promises.
         * (Leaving them was a leak on every partial failure.) */
        for (int i = 0; i < count; i++) {
            if ((*results)[i]) {
                UVASYNC_FREE((*results)[i]);
            }
        }
        UVASYNC_FREE(*results);
        UVASYNC_FREE(*result_sizes);
        *results = NULL;
        *result_sizes = NULL;
        return UVASYNC_ERROR;
    }
    return UVASYNC_OK;
}
