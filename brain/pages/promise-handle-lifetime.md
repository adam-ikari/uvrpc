---
id: promise-handle-lifetime
title: "Promise 句柄寿命：uv_close 是延迟的，且 ASan 在本项目对它全盲"
category: concept
status: active
tags: [libuv, promise, memory-safety, valgrind, testing]
created: "2026-10-11T04:13:02"
updated: "2026-12-17T15:16:53"
---

<!-- compiled_truth -->
## Constraint

`uv_close(handle, cb)` **closes nothing** — it queues the close, and libuv does not read the handle until the next `uv_run()`. So any struct containing a `uv_async_t`/`uv_timer_t` must keep its memory alive for "at least one loop turn after the caller returns".

Three historical defects were three consequences of the same mistake (commit `0ff646c`):

1. `uvrpc_promise_destroy()` freed the struct **immediately** after queueing the close → valgrind reported `Invalid read of size 8 at uv_run`, the block freed in `uvrpc_promise_destroy` and allocated in `uvrpc_promise_create`. 56 reads. **Never crashed**, because the freed block was usually still mapped and not yet reused — the worst kind of "no crash".
2. `uvrpc_promise_all_sync()` / `race_sync()` put the combined promise **on the stack** and then cleaned it up → the frame was dead once the function returned, and the next `uv_run()` **SIGSEGV**ed. This one really crashes.
3. `uvrpc_promise_race()` released the context only after all participants reported → a loser that never finishes leaks (measured 24 bytes definitely lost). race is decided at the first callback; there is no reason to wait.

## Why ASan is blind here

`deps/libuv/build/libuv.a` is a **prebuilt, non-instrumented** archive. ASan's shadow checks are inlined into instrumented code: library code poisons shadow memory on alloc/free, but **libuv, which reads it, performs no checks**. So a defect like #1 ("libuv reads freed memory") is invisible to ASan throughout (measured: the full ASan suite including detect_leaks is green, while valgrind reports 56 invalid reads on first run).

**Conclusion: in this project, promise/handle lifetime defects can only be adjudicated with valgrind; ASan is not evidence.**

## How the gate is built

- Run valgrind on **a pure C acceptance test** (`tests/acceptance/promise_lifetime.c`), not on gtest: in this environment valgrind reports **73 mismatched free()** from gtest's own `~basic_stringstream`, drowning the real ones.
- The ctest entry `promise_lifetime_memcheck` (`--error-exitcode=9 --errors-for-leak-kinds=definite`), ~0.5s, is worth keeping permanently.
- It is paired with a plain-run `promise_lifetime`: only defect #2 is visible to a plain run.

Each defect was reinjected to verify the gate (reinject → run ctest → confirm failure):

| Defect | Plain run | memcheck |
|---|---|---|
| destroy frees before close | missed | **caught** |
| sync combinator's combined promise on the stack | **caught** | **caught** |
| race context leak | missed | **caught** |

## Detail traps

- Setting a loser's callback to **NULL is wrong**: `promise_async_callback()` calls `uv_unref()` only when the callback is non-null, while a participant gets `uv_ref`ed as soon as it settles. A NULL callback leaves the loser holding a ref nobody will ever drop, so the loop has a referenced handle but no pending events → the next `uv_run(UV_RUN_ONCE)` **blocks forever** (a failure turns into a hang rather than an error). The fix is to use a no-op function.
- `uv_close` cannot be queued twice (libuv `assert(!uv__is_closing(handle))`), so the same object cannot be `destroy()`ed after `cleanup()`.
- There are **no** production callers of `uvrpc_promise_race` / `uvrpc_promise_all` in the tree, only examples and tests.


## Timeline

- time: 2026-10-11T04:13:02
  kind: decision
  summary: "Created this page: Promise 句柄寿命：uv_close 是延迟的，且 ASan 在本项目对它全盲"
  source: "0ff646c 修复三处 promise 生命周期缺陷"
  affects: [promise-handle-lifetime]

- time: 2026-10-11T04:13:31
  kind: decision
  summary: "libuv 的 uv_close() 只是排队关闭，句柄内存必须活到 loop 跑完关闭回调为止；本项目里 ASan 对这一类缺陷结构性失明，必须用 valgrind 门禁。"
  source: 0ff646c
  affects: [promise-handle-lifetime]

- time: 2026-12-16T13:22:30
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [promise-handle-lifetime]

- time: 2026-12-17T08:42:24
  kind: evidence
  summary: "all() 与 race 同规：上下文释放前先摘除仍指向它的参与者。旧实现按 remaining 倒数，永不 settle 的参与者把 ctx 和已拷贝结果永久钉住；valgrind 实测 120 bytes（56 direct + 64 indirect）definitely lost，修复后 0。摘除用 no-op 并清空 callback_data，default.txt 的 all-detach 变异守住该断言。"
  source: 8d487ce
  affects: [promise-handle-lifetime]

- time: 2026-12-17T15:16:53
  kind: evidence
  summary: "等待侧同理：uvasync_submit_and_wait / uvasync_submit_batch_and_wait 超时放弃时，不能销毁任务仍持有的 result promise。未获 permit 先 cancel 等待项并就地释放；已获 permit 则标 abandoned，由任务自己归还 permit、结清 waitgroup、销毁 promise，且不再执行 fn()。否则 permit 唤醒后经悬空指针装回调、写入已返回的栈帧；批量场景还会让 pending 计数和 loop 关闭永远不成立。"
  source: "5b4b685；tests/unit/test_async.cpp TimedOut*"
  affects: [promise-handle-lifetime]
