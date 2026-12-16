---
id: async-callback-lifetime-token
title: "异步回调的寿命：用间接 token 而非延后释放 ctx"
category: decision
status: active
tags: [libuv, lifetime, async, callback, refcount]
created: "2026-11-30T11:53:01"
updated: "2026-12-16T12:42:21"
---

<!-- compiled_truth -->
## Constraint

Response callbacks issued by await / combinators may arrive after the caller has already freed the async ctx because of a timeout, or they may never arrive. Must neither crash nor leak in either case.

## Overturned approach: outstanding-based deferred free

First add an outstanding counter to the ctx, +1 per in-flight call, and have ctx_free set pending_free, freeing only when the last callback drops the count to 0. Under the CI-equivalent ASan build on 2026-11-30 this exposed two deadlocks:

- SAMELOOP / INPROC dispatch synchronously, so the callback completes before `uvrpc_client_call()` returns; if the count is incremented after the call, it stays at 1 forever.
- More fundamental: after a silent server timeout the callback never comes, the count never reaches zero, and the ctx leaks (ASan reported 1352 bytes).

Both attempts failed, which means the premise "wait for the callback to free" is itself wrong.

## Current approach: indirection token + pending-slot release hook

- The callback does not receive `uvrpc_async_ctx_t*` directly but a heap-allocated `async_call_token_t` holding a `ctx` pointer and refs.
- `uvrpc_async_ctx_free()` first sets `token->ctx = NULL` and then frees the ctx: a late callback sees NULL, safely does nothing, and never touches the freed ctx.
- The token's reference hangs off the client's pending slot (`uvrpc_client_call_with_release()`, `src/uvrpc_client_internal.h`): when the slot is released — response arrived, timeout reclamation, or client destruction — the release hook is called once. So there is a definite release point even if the callback never comes.
- The combinator's per-call slot is also heap-allocated and freed by the release hook, so the slot is not inline memory inside the ctx that would dangle after ctx_free.

refs and the pending-slot release are complementary: refs keep things alive until the callback arrives, the release hook guarantees a definite free; neither alone is enough.

## Criterion

The CI ASan job (system allocator + `-fsanitize=address`) is the gate. Under mimalloc/Release freed blocks are still mapped, so this kind of UAF and leak is silent. The four generated_* tests, await_span, and Endpoint.Timeout* all leaked under the old approach; after the change 203/203 pass.

## Next time

Any new code that "takes a reference first and waits for the callback to return it" must first answer: who returns it if the callback never comes? Concentrate the return point on the slot that owns that call, rather than waiting for the callback.


## Timeline

- time: 2026-11-30T11:53:01
  kind: decision
  summary: "Created this page: 异步回调的寿命：用间接 token 而非延后释放 ctx"
  source: "2026-11-30 ASan 实际使用验证 / src/uvrpc_async.c"
  affects: [async-callback-lifetime-token]

- time: 2026-11-30T11:53:01
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "2026-11-30 ASan 实际使用验证"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T07:35:25
  kind: evidence
  summary: "2026-12-16: request/response 的 user_data 库从不写入，恒为 NULL；文档已写明。220/220"
  source: "2026-12-16 Quadra 任务 / user_data docs"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T07:41:37
  kind: evidence
  summary: "2026-12-16: promise_race 生命周期契约写入头文件（决定时释放上下文；数组被复制；参与者/combined 须活到决定时刻）。220/220"
  source: "2026-12-16 Quadra 任务 / race docs"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T07:51:20
  kind: evidence
  summary: "2026-12-16: *_sync 失败时不写 result/result_size（只在成功路径填充），头文件已注明。220/220"
  source: "2026-12-16 Quadra 任务 / sync outputs"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T08:07:43
  kind: evidence
  summary: "2026-12-16: 新增用例：race 对已拒绝参与者传播拒绝（combined rejected、错误码与消息一致）。220/220 含 memcheck"
  source: "2026-12-16 Quadra 任务 / race rejection"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T08:26:27
  kind: evidence
  summary: "2026-12-16: 新增用例：allSettled 对空载荷 fulfilled 项记录 status=1、size=0。221/221"
  source: "2026-12-16 Quadra 任务 / settled empty"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T08:33:20
  kind: evidence
  summary: "2026-12-16: 新增用例：waitgroup 完成 promise 只属于取得它的那一轮，跨轮不复用。222/222"
  source: "2026-12-16 Quadra 任务 / waitgroup cycle"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T08:45:41
  kind: evidence
  summary: "2026-12-16: 新增用例：semaphore 一次 release 只唤醒一个等待者。223/223"
  source: "2026-12-16 Quadra 任务 / semaphore"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T08:54:08
  kind: evidence
  summary: "2026-12-16: context_free 仅在 data 非 NULL 时调用 cleanup，且不拥有 data。223/223"
  source: "2026-12-16 Quadra 任务 / context docs"
  affects: [async-callback-lifetime-token]

- time: 2026-12-16T12:42:21
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [async-callback-lifetime-token]
