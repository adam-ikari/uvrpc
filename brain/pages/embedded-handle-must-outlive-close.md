---
id: embedded-handle-must-outlive-close
title: "内嵌 libuv handle 的结构体必须活到 close 回调"
category: decision
status: active
tags: [libuv, memory-safety, teardown, valgrind, transport]
created: "2026-10-11T05:24:18"
updated: "2026-12-16T12:54:55"
---

<!-- compiled_truth -->
## Constraint

When a heap struct **embeds** a `uv_*_t` handle, `uv_close()` only **queues** the close: libuv keeps holding a pointer to that handle until a later loop turn actually executes it. Such a struct **must not be `free()`d right after `uv_close()`** — the free must be attached to the close callback.

`uv_close(..., NULL)` throws that signal away. One sweep of `uv_close(.*NULL)` over the library found 14 sites: **11 followed by `uvrpc_free()`** (6 IPC + 5 TCP), all this defect; the other 3 are in primitives (promise / semaphore / waitgroup), which do not free their host after queueing, and whose normal callers live in `main()` scope where the loop keeps turning, so they are out of scope. **After the 2026-10-11 fix, src/ contains no `uv_close(..., NULL)` followed by an immediate free.**

## Evidence (2026-10-11)

Two new gates (both valgrind `--error-exitcode=9`):

- `tests/acceptance/client_teardown.c` → `client_teardown_memcheck`, **51 invalid accesses** before the fix, in three classes by block:
  - **344/352 bytes** = `uvasync_scheduler_t` (semaphore + waitgroup each embed a `uv_async_t`): `uvasync_scheduler_destroy()` queued the close then immediately `UVASYNC_FREE`d. The **first** `uv_run()` after `uvrpc_client_free()` reads it — the `await_span` unit test alone had 88 before the fix.
  - **65,928 bytes** = `uvbus_ipc_client_t` (containing a 64KB `read_buffer`): the client branch of `ipc_disconnect()`.
  - **304 bytes** = `uvbus_ipc_server_t` (embedding `listen_pipe`): the server branch of the same function.
- `tests/acceptance/listen_failure.c` → `listen_failure_memcheck`, **15** before the fix (296 bytes = `uvbus_tcp_server_t`). It only covers the bind failure in the **error path**: TCP via "two servers fighting over one port" (EADDRINUSE), IPC via "the parent directory of the socket path does not exist".

All three classes are **completely symptom-free behaviourally**: the block is still mapped, not reused, and what is read is stale but readable memory. So it never crashes, and only valgrind catches it — plain runs are OK in both states. ASan is blind to this class in this repo (libuv is a precompiled, uninstrumented static library); valgrind is the gate.

## Rejected approach: "draining the loop" in teardown

```c
uv_run(scheduler->ctx->loop, UV_RUN_NOWAIT);   /* tried, wrong */
UVASYNC_FREE(scheduler);
```

Two independent reasons rule it out:

1. When `loop->stop_flag != 0`, `uv_run()` **skips the whole while body**, and that flag is only cleared at the end of the function (`deps/libuv/src/unix/core.c`). `uvrpc_await()` leaves it at 1 via `uv_stop()`, so the drain **silently becomes a no-op exactly where it is most needed**; in Release `await_span` / `span_invariance` segfault directly, while Debug passes.
2. When the flag is 0 it really runs, driving uvbus's own queued closes while `uvbus_free()` has not run yet — i.e. re-entering `client_destroy()` on a half-dismantled object.

## Current approach

**Countdown**: the struct gains `pending_closes`; `uv_close(handle, cb)` runs first, then the existing `*_cleanup()`s (they see `uv_is_closing()` and skip their own queueing, but the accounting is still done), and the last close callback frees the whole block. Embedding **two** handles forces a countdown; with only one callback, the second handle still points into a freed block after the first fires.

**How to recover the owner:**

- By default use **`offsetof`** and leave `handle->data` alone. `data` points at the semaphore / transport and is read by `semaphore_async_callback()`, `on_server_connection()`; between `uv_close()` and the close actually executing, **already-signalled async / accept events can still be dispatched** — rewriting `data` then would hand the scheduler to a callback as if it were a semaphore. The six IPC sites take this route.
- **Exception**: when it can be proven that the callback reading `data` can no longer fire, re-pointing in place and reusing the existing callback is less code. TCP's `tcp_disconnect` already did this (with a comment on the timing), and the 5 error paths in this repo follow the same pattern: on bind failure nothing was listening, and on listen failure `uv_listen` already returned an error and the connection callback was never armed, so neither can reach `on_server_connection()`.

## Leftover

`listen_failure` can only cover the bind case out of the 5 TCP error paths; realloc / listen / read_start / accept remain unreachable by tests and rely on mechanical changes identical in form to bind.

Caller contract: after `uvasync_scheduler_destroy()` the `scheduler` is immediately unusable, but **the loop it lives on must keep turning**, otherwise that memory is never freed.


## Timeline

- time: 2026-10-11T05:24:18
  kind: decision
  summary: "Created this page: 内嵌 libuv handle 的结构体必须活到 close 回调"
  source: "2026-10-11 修复 scheduler/IPC 拆解期 UAF"
  affects: [embedded-handle-must-outlive-close]

- time: 2026-10-11T05:25:16
  kind: decision
  summary: "堆结构体嵌 uv_*_t 时不能在 uv_close() 后立刻 free；释放要挂到 close 回调。"
  source: "tests/acceptance/client_teardown.c, src/uvasync.c, src/uvbus_transport_ipc.c"
  affects: [embedded-handle-must-outlive-close]

- time: 2026-10-11T05:37:11
  kind: decision
  summary: "堆结构体嵌 uv_*_t 时不能在 uv_close() 后立刻 free；释放要挂到 close 回调。owner 用 offsetof 恢复，除非能证明读 data 的回调已不可能触发。"
  source: "tests/acceptance/client_teardown.c, tests/acceptance/listen_failure.c, src/uvasync.c, src/uvbus_transport_ipc.c, src/uvbus_transport_tcp.c"
  affects: [embedded-handle-must-outlive-close]

- time: 2026-10-17T18:24:03
  kind: evidence
  summary: "vtable 的 disconnect 从两个方向可达：总线 disconnect 一次、vtable free 出栈时再一次——uvrpc_client_free() 的常规路径两条都会走到（client_destroy 先 uvrpc_client_disconnect 再 uvbus_free）。所以第二遍必须按构造是 no-op。五个驱动都靠\"置空 impl 指针\"实现；TCP 的 client 分支还额外用 uv_is_closing() 兜一层，并有一个 else 分支就地释放。置空是承重的：拔掉 IPC 的置空，新门禁 teardown_orders 在第一行 IPC 就死（libuv 里同一个 pipe 二次 close）。"
  source: "2026-10-17 tests/acceptance/teardown_orders.c（20 行 = 5 传输 × 4 释放顺序）"
  affects: [embedded-handle-must-outlive-close]

- time: 2026-12-16T12:54:55
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [embedded-handle-must-outlive-close]
