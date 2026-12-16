---
id: async-callback-lifetime-token
title: "异步回调的寿命：用间接 token 而非延后释放 ctx"
category: decision
status: active
tags: [libuv, lifetime, async, callback, refcount]
created: "2026-11-30T11:53:01"
updated: "2026-12-16T08:54:08"
---

<!-- compiled_truth -->
## 约束

await / 组合器发出的响应回调，可能在调用方已经因超时而释放 async ctx 之后才到达，也可能永远不到达。要在两种情况下都不崩溃、不泄漏。

## 被推翻的做法：outstanding 延后释放

先给 ctx 加 outstanding 计数，每个在途调用 +1，ctx_free 设 pending_free，等最后一个回调把计数减到 0 才真正释放。在 2026-11-30 的 CI 同款 ASan 构建下暴露两个死结：

- SAMELOOP / INPROC 是同步派发，回调在 `uvrpc_client_call()` 返回前就跑完；计数若在调用之后才加，就永久停在 1。
- 更根本的：silent server 超时后回调永远不来，计数永不归零，ctx 泄漏（ASan 报 1352 字节）。

两个尝试都失败，说明"等回调来释放"的前提本身不成立。

## 现行做法：间接 token + pending 槽 release hook

- 回调不直接拿 `uvrpc_async_ctx_t*`，而是拿一个堆分配的 `async_call_token_t`，里面是 `ctx` 指针和 refs。
- `uvrpc_async_ctx_free()` 先把 `token->ctx = NULL` 再释放 ctx：迟到的回调看到 NULL，安全无操作，不再碰已释放的 ctx。
- token 的引用挂到 client 的 pending 槽上（`uvrpc_client_call_with_release()`，`src/uvrpc_client_internal.h`）：槽被释放时——响应到达、超时回收、或 client 销毁——调用一次 release hook。所以回调不来也有确定的释放点。
- 组合器的 per-call slot 也改为堆分配，由 release hook 释放，避免 slot 作为 ctx 内嵌内存在 ctx_free 后变悬垂。

refs 与 pending 槽 release 互补：refs 管回调到来前的存活，release hook 管确定释放，缺一不可。

## 判据

CI 的 ASan job（system allocator + `-fsanitize=address`）才是门禁。mimalloc/Release 下释放块仍映射，这类 UAF 和泄漏都静默。generated_* 四个测试、await_span、Endpoint.Timeout* 在旧做法下全部泄漏，改后 203/203 通过。

## 下次

任何"先取引用等回调还"的新代码，都要先回答：回调不来时谁还？把归还点收敛到拥有那次调用的槽上，而不是等回调。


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
