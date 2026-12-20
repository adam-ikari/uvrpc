/* uvasync: tasks that hold a permit across turns, so the concurrency limit is
 * visible (with a limit of 2, at most two are active at once). */
#include <stdio.h>
#include <stdint.h>

#include <uv.h>

#include "uvasync.h"
#include "uvrpc_primitives.h"

#define TASKS 4
#define LIMIT 2

typedef struct {
    uv_timer_t timer;
    uvrpc_promise_t* promise;
    int id;
} delayed_t;

static uv_loop_t* g_loop;
static uvasync_scheduler_t* g_sched;
static delayed_t g_tasks[TASKS];
static int g_active_seen_max;

static void delayed_done(uv_timer_t* timer) {
    delayed_t* d = (delayed_t*)timer->data;
    int active = uvasync_scheduler_get_active_count(g_sched);
    if (active > g_active_seen_max) g_active_seen_max = active;
    printf("[task %d] finishing, active=%d\n", d->id, active);
    int value = d->id;
    uvrpc_promise_resolve(d->promise, (const uint8_t*)&value, sizeof(value));
    uv_close((uv_handle_t*)&d->timer, NULL);
}

static void delayed_task(void* data, uvrpc_promise_t* promise) {
    delayed_t* d = (delayed_t*)data;
    printf("[task %d] started, active=%d\n", d->id,
           uvasync_scheduler_get_active_count(g_sched));
    d->promise = promise;
    uv_timer_init(g_loop, &d->timer);
    d->timer.data = d;
    uv_timer_start(&d->timer, delayed_done, 20, 0);
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);
    g_loop = &loop;

    uvasync_context_t* ctx = uvasync_context_create(&loop);
    g_sched = uvasync_scheduler_create(ctx, LIMIT);

    uvrpc_promise_t* promises[TASKS];
    for (int i = 0; i < TASKS; i++) {
        g_tasks[i].id = i;
        g_tasks[i].promise = NULL;
        promises[i] = uvrpc_promise_create(&loop);
        uvasync_submit(g_sched, delayed_task, &g_tasks[i], promises[i]);
    }

    int rc = uvasync_scheduler_wait_all(g_sched, 2000);
    const uvasync_stats_t* stats = uvasync_scheduler_get_stats(g_sched);
    printf("[main] wait_all=%d peak_active=%llu max_active_seen=%d completed=%llu\n",
           rc, (unsigned long long)stats->peak_concurrency, g_active_seen_max,
           (unsigned long long)stats->total_completed);

    for (int i = 0; i < TASKS; i++) uvrpc_promise_destroy(promises[i]);
    uvasync_scheduler_destroy(g_sched);
    uvasync_context_destroy(ctx);
    for (int i = 0; i < 50; i++) { if (uv_run(&loop, UV_RUN_NOWAIT) == 0) break; }
    printf("[main] loop close=%d\n", uv_loop_close(&loop));
    return 0;
}
