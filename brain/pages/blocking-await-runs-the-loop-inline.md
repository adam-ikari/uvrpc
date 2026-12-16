---
id: blocking-await-runs-the-loop-inline
title: "阻塞式 await：内联跑 loop，而不是 setjmp/longjmp 跳转"
category: decision
status: active
tags: [async, event-loop, libuv, memory-safety, transport-invariance]
created: "2026-10-09T01:11:21"
updated: "2026-12-16T12:43:25"
---

<!-- compiled_truth -->
## Contract

`uvrpc_client_call_async()` and `uvrpc_promise_wait()` both wait **blockingly**: they drive the
event loop in their own stack frame until the result is in place. The callback does not jump; it only
**stops the loop** (`uv_stop`) and lets `uv_run()` return, after which the caller re-checks the loop condition.

## Why not longjmp out of the callback

The original implementation built "coroutines" with `setjmp`/`longjmp`: the response callback longjmped straight back to the wait point. Two consequences:

1. **It skips libuv's cleanup path.** Socket transport responses are invoked from inside `uv__read()`, so jumping out bypasses `uvrpc_free(buf->base)` at the end of `on_client_read()`. Measured: each await leaked the 64 KB read buffer libuv had just allocated (one each for TCP/IPC/UDP), invisible for INPROC/SAMELOOP since they don't go through the read path.
2. **It skips the callback's own epilogue**, so any code that would run after the callback on that path cannot be relied on.

With `uv_stop` the callback returns normally, libuv finishes the read path and the transport frees the buffer, and the waiting side re-checks the condition after `uv_run()` returns. `setjmp.h` and the two `jmp_buf`s have been removed from `uvrpc_async_ctx`.

## The wait loop must use UV_RUN_ONCE

`UV_RUN_DEFAULT` returns only when no referenced handles remain on the loop, and a connected client is one. Waiting with it = the response is received inside a `uv_run()` that never returns, and the wait condition never gets a chance to be re-checked.
**This is exactly the anti-pattern this project's `brain` flow pages had already written down**, and the library stepped into it itself.

Measured (with the defect present, the server always replies):

| Scenario | `UV_RUN_DEFAULT` | `UV_RUN_ONCE` |
|---|---|---|
| INPROC / SAMELOOP | returns | returns |
| TCP / IPC / UDP | **never returns** | returns |

The two loopback transports hold no socket handles, so they happen to behave as if correct — `examples/async_await_demo.c` and `async_chain_demo.c` both use INPROC, which is why the defect was invisible to everyone.

## Key detail: when the loop mode is observable

**Not observable when the response arrives.** The callback calls `uv_stop`, so either mode returns. Nor with a deadline — the timer also just stops the loop. So test cases where "the server replies" (including the one I first wrote) **cannot catch** this defect. The only thing that distinguishes the modes is `uvrpc_promise_wait()`: it has no callback shortcut that stops the loop, so its loop condition can only be re-checked when `uv_run()` returns. `tests/acceptance/await_span.c` therefore asserts the promise_wait cell.

**"No deadline + never replies" cannot return on socket transports in either mode**: no events, and the connection keeps the loop referenced. That is not a fixable defect but the literal meaning of "the caller accepts an infinite wait"; the library cannot distinguish "slow" from "never". To be able to return, a deadline is required.

## uv_close is deferred: handles must not be embedded in structures that can be freed

Three independent instances of the same class of bug, all measured to crash:

- `uvrpc_async_ctx` embedded a `uv_timer_t`, while `uvrpc_async_ctx_free()` may be called with the timer still armed (the deadline is still running when await succeeds immediately). Iterating the loop after the free writes into freed memory → segfault.
  **Changed to heap allocation**, freed by the close callback.
- `uvrpc_async_all()` / `uvrpc_async_any()` put the timeout timer on the **stack frame** and then `uv_close`d it. The close is queued, the stack frame is already gone, and the next loop iteration touches a dead frame. **Changed to heap allocation + free in the close callback**.
- In the same file, `uv_async_exec()` / `uvrpc_async_timeout()` / `uvrpc_async_cancel_all()` repeatedly `uv_timer_init()` / `uv_close()`d the same memory. **Changed to arm/stop reusing one handle, closed centrally by ctx_free**.

The same trap on the test side: the cleanup of `uvrpc_promise_t` / `uvrpc_semaphore_t` / `uvrpc_waitgroup_t` embeds and closes a `uv_async_t`, so in `tests/unit/test_primitives.cpp` these three must be **fixture members, not locals** — otherwise the test segfaults itself.

## Promise.combinator context must live until the last participant

`uvrpc_promise_race()` used to `free(ctx)` in the **first** callback, while every raced promise held that pointer: any later settle read freed memory. Measured: N promises, winner first, losers later → **one use-after-free per loser**. Changed to a `remaining` counter, freed by the last participant. The early return (any reject) of `uvrpc_promise_all()` had the same context leak; now every exit decrements and frees at zero.

## wait() must report an error for an unsettled promise

`uvrpc_promise_wait()` used to return `promise->error_code`, which is 0 = `UVRPC_OK` while pending. The caller (exactly the example in the header) would read a result on a success that never happened. It now returns `UVRPC_ERROR_TIMEOUT`. `uvrpc_promise_get_result()` zeroes its out parameters on failure — the documented example ignores its return value.

## Tests

- `tests/unit/test_primitives.cpp`: 17 cases, promise state machine / combinators / semaphore quota return / waitgroup. These 1000 lines previously had **zero tests**, covered only by the examples.
- `tests/acceptance/await_span.c`: await semantics across 5 transports. Asserts "the handler runs once when the server replies" (otherwise a resent request would also look like success), byte equality, and the promise_wait cell — the only cell that can distinguish the loop mode.

**Regression check**: change the loop in `uvrpc_promise_wait()` back to `UV_RUN_DEFAULT` and `await_span` fails with exit 1 on IPC/TCP.

## Relation to existing constraints

Zero mutable globals still holds (no file-scope mutable variables were introduced here). Cross-transport invariance is this project's existing acceptance methodology; here it is first applied to **blocking waits** rather than only request/response — and "which transport holds a handle" is exactly what decides whether the wait can return.


## Timeline

- time: 2026-10-09T01:11:21
  kind: decision
  summary: "Created this page: 阻塞式 await：内联跑 loop，而不是 setjmp/longjmp 跳转"
  source: "2026-10-09 会话：src/uvrpc_async.c + src/uvrpc_primitives.c 全量审计"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-10-09T01:11:35
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "2026-10-09 会话：全量审计 src/uvrpc_async.c / src/uvrpc_primitives.c（此前两者在 tests/ 里零命中）"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-10-09T12:30:54
  kind: note
  summary: "重试路径同批审计：uvrpc_async_retry / retry_with_backoff 曾零测试且四条故障 —— 只重试一次（延迟回调 retry_ctx 内含正在运行的 timer，释放后无法再触发）、重试 timer 从不 uv_close 导致 uv_loop_close 永久 UV_EBUSY、返回 UVRPC_ERROR 被误当失败（concurrent_demo 一直打印 Retry failed）、以及服务端报错时返回 UVRPC_OK。改为内联 retry_loop + 堆分配 backoff_delay。另发现 uvrpc_async_race() 在公开头文件里声明但全库无定义，任何调用者链接失败"
  source: "tests/unit/test_retry.cpp, 2026-10-09"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-10-10T07:33:28
  kind: note
  summary: "阻塞式 await 的结构性后果：pending_results[] 在等待循环外恒为 NULL，所以 uvrpc_async_get_pending_count() 恒返回 0（实测 60 次调用、其中 53 次服务端失败、deadline 有失效有不失效，峰值 0）。ctx->call_count 只被写 0 从不自增，concurrent_indices[] 声明后从未使用。cancel_all 的 pending 清理分支同理不可达，它真正的作用是放弃一个"
  source: "examples/concurrent_demo.c, include/uvrpc_async.h, 2026-10-10"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-10-10T11:29:51
  kind: reversal
  summary: "推翻上一条 timeline 里保留并加警告的结论：维护者决定不留。uvrpc_async_get_pending_count() 已从公开头文件与实现中删除（它数的东西按构造恒为空，只能返回 0；两个断言 0==0 的测试一起删掉——那是在给一个不可能报出别的东西的函数钉死行为）。ctx->call_count（只被写 0，从不自增）与 concurrent_indices[]（声明后从未使用）一并删除。cancel_all 里对 pending_results 的清扫保留，理由是它与 ctx_free 中同一字段上的同一循环对称，且注释已写明它在等待语义下不可达"
  source: "维护者决定 2026-10-10; src/uvrpc_async.c, include/uvrpc_async.h, tests/unit/test_async.cpp"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-11-10T09:02:34
  kind: evidence
  summary: "服务端处理器不能\"等另一个服务再答复\"：`uvrpc_request_t` 是 `src/uvrpc_server.c` 里分发函数栈上的局部变量，`method`/`params` 也只在处理期间有效，处理器返回后既不能补发响应也没有可挂起的地方。而阻塞式 await 会内联再跑一次 loop（见 blocking-await-runs-the-loop-inline），在处理器里调用它等于在回调中嵌套 uv_run。因此跨服务编排只能放在调用方（客户端或独立的网关进程）在其自己的循环里依次发起：新示例 examples/shop_client.c 就是这样组合 inventory 与 audit 两个进程的，schema/shop.fbs 里也写明了这一点。谁要收紧这条限制，必须先改掉请求对象的栈生命周期。"
  source: "src/uvrpc_server.c, examples/shop_client.c, schema/shop.fbs"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-11-10T11:25:55
  kind: evidence
  summary: "oneway 的判据从\"响应表名叫 EmptyResponse\"改成方法声明上的 `(oneway)` 属性。旧规则把协议语义挂在表名上：改名即改线格式，而且生成器第 227 行本来就会剥掉方法上的 `(xxx)` 属性、却只用了 (stream)，(oneway) 被扔掉后再靠名字反推。

实现要点：uvrpcc.py 在剥离属性之前读 `is_oneway = '(oneway)' in line`（与 is_stream 同一处）；flatcc 不接受未声明的自定义属性，所以用到它的 schema 必须写 `attribute \"oneway\";`（否则 flatcc 报 unknown attribute not declared）。仓库内所有原本靠名字被判成 oneway 的方法（log_service 的 Log/LogBatch/QuickLog、benchmark_server 的 Log、shop 的 Record）都已在 schema 中显式声明；benchmark.fbs 的 Echo(EmptyRequest):EmptyResponse 本来就没有调用方、注释说它是 latency 测试，因此按普通请求-响应处理，没有加属性。"
  source: "tools/uvrpcc.py, schema/*.fbs"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-11-10T11:26:08
  kind: note
  summary: "上一条 oneway 属性的记录应属 oneway-is-declared-not-inferred 页，与本页（阻塞 await 内联跑 loop）无关，勿据此页引用。"
  source: brain hygiene
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-12-16T12:43:25
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [blocking-await-runs-the-loop-inline]
