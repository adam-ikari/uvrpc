# uvasync scheduler

`uvasync_scheduler_t` limits how many callback-style tasks run at once. It
wraps a semaphore: `uvasync_submit()` hands the task a promise and runs the
task function when a permit is free. With `max_concurrency = 0` there is no
limit.

## Seeing the limit

Compiled from `docs/api-reference/examples/uvasync_scheduler.c`: four tasks
that hold their permit across loop turns (a timer settles each promise), with
`LIMIT = 2`.

```c
g_sched = uvasync_scheduler_create(ctx, LIMIT);
uvasync_submit(g_sched, delayed_task, &g_tasks[i], promises[i]);
int rc = uvasync_scheduler_wait_all(g_sched, 2000);
```

Measured output:

```
[task 0] started, active=1
[task 1] started, active=2
[task 0] finishing, active=2
[task 1] finishing, active=2
[task 2] started, active=1
[task 3] started, active=2
[task 2] finishing, active=2
[task 3] finishing, active=2
[main] wait_all=0 peak_active=2 max_active_seen=2 completed=4
[main] loop close=0
```

Tasks 2 and 3 only start after 0 and 1 have settled: `active` never exceeds 2.

## Surface

| Call | Meaning |
|---|---|
| `uvasync_context_create(loop)` / `_create_new()` | Wrap an existing loop / own a new one. |
| `uvasync_scheduler_create(ctx, max)` | One scheduler per context; `max = 0` is unlimited. |
| `uvasync_submit(sched, fn, data, promise)` | Queue one task. `fn(data, promise)` runs when a permit is free. |
| `uvasync_submit_batch(sched, tasks, count, promises)` | Not atomic: on failure the earlier tasks stay owned by the scheduler. |
| `uvasync_scheduler_set_concurrency(sched, max)` | Resize the limit at any time. |
| `uvasync_scheduler_wait_all(sched, timeout_ms)` | Run the loop until all submitted tasks settled (`0` = wait forever). |
| `uvasync_submit_and_wait(...)` / `_batch_and_wait(...)` | Submit and block; on timeout the task is abandoned safely. |
| `uvasync_scheduler_get_active_count/_pending_count/_get_stats` | What is running, waiting, and what happened. |

## Destroy

`uvasync_scheduler_destroy()` does **not** wait. It runs one non-blocking loop
turn, queues the closes and returns. The block itself outlives outstanding
tasks (it is released when the last one settles), so a task completing later
never reads freed memory -- but the caller must not free data a running task
still uses. A task still queued for a permit is never admitted. Pump the loop
afterwards, or the closes never run.

The scheduler is single-threaded, like the rest of the library: one scheduler
belongs to one loop on one thread.

See also the full [API index](./index).
