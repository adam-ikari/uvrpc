---
id: error-code-specificity
title: "裸 UVRPC_ERROR 一律换成语义匹配的具体错误码"
category: decision
status: active
tags: [diagnostics, api, error]
created: "2026-11-25T15:51:39"
updated: "2026-12-16T09:11:00"
---

<!-- compiled_truth -->
## 问题与判据

`src/` 里有 15 处裸 `return UVRPC_ERROR;`，调用方只能知道"出错了"，无法区分原因。而枚举里早有 `ALREADY_EXISTS` / `INVALID_STATE` / `INVALID_PARAM` / `IO` 等具体码，`uvrpc_strerror()` 也有对应文本。最明确的遗漏是 `uvrpc_server_register()` 的重复注册：`server.c:365` 同类情况已返回 `ALREADY_EXISTS`，`server.c:427` 却返回裸错误。

判据：所有 15 处换成语义匹配的具体码；现有测试不得因依赖旧值而失败（真有消费者则停手报告）；新增测试必须能拦住"退回裸错误"的负控。

## 映射

- `uvrpc_server.c` 重复注册 → `UVRPC_ERROR_ALREADY_EXISTS`
- `uvrpc_async.c` 的 `!ctx->is_running` → `UVRPC_ERROR_INVALID_STATE`
- `uvrpc_async.c` / `uvrpc_primitives.c` 的 `uv_timer_init` / `uv_async_init` 失败 → `UVRPC_ERROR_IO`（底层句柄资源失败）
- `uvrpc_flatbuffers.c` 的 `start_frame()` 失败 → `UVRPC_ERROR_IO`；`verified_root()` 失败 → `UVRPC_ERROR_INVALID_PARAM`（收到的帧不是合法 flatbuffer）
- `uvrpc_client.c` 三处编码失败 → **透传** `uvrpc_encode_request()` 的返回码，不再压平成通用错误

只改 `src/` 返回码；不改枚举、线格式、公开 API、5 传输行为。错误码数值稳定，ABI 不变。

## 验证

- 负控：把重复注册的 `ALREADY_EXISTS` 改回裸 `UVRPC_ERROR`，`failure_modes` 报 1 项 FAIL；恢复后通过。
- `failure_modes.c` 新增 `case_local_error_codes()`：重复注册、未进入 async block 的调用、NULL client、坏帧解码四种具体码断言。
- 全量 207/207 通过，无测试依赖旧返回码。


## Timeline

- time: 2026-11-25T15:51:39
  kind: decision
  summary: "Created this page: 裸 UVRPC_ERROR 一律换成语义匹配的具体错误码"
  source: "2026-11-25 src/* 15 处 + failure_modes"
  affects: [error-code-specificity]

- time: 2026-11-25T15:51:39
  kind: decision
  summary: "记录 15 处裸错误的分类映射、负控与边界"
  source: "2026-11-25 src/uvrpc_{async,client,server,primitives,flatbuffers}.c"
  affects: [error-code-specificity]

- time: 2026-11-25T15:51:39
  kind: evidence
  summary: "负控：重复注册改回裸 UVRPC_ERROR 时 failure_modes 报 FAIL；修复后 207/207"
  source: "2026-11-25 build-verify ctest + negative control"
  affects: [error-code-specificity]

- time: 2026-12-16T04:35:15
  kind: evidence
  summary: "2026-12-16: uvrpc_request_send_response 忽略 status 参数（发普通结果帧），failure_modes [4/4] 现已钉住该现状：非 OK status 下调用方看到 status=0/error_code=0/frame_type=1。build-verify 220/220"
  source: "2026-12-16 Quadra 任务 / failure_modes"
  affects: [error-code-specificity]

- time: 2026-12-16T04:50:10
  kind: evidence
  summary: "2026-12-16: send_response 的 status 参数不再被丢弃：非 OK 时发 RESPONSE_ERROR 帧（type=3），调用方拿到 error_code=status、result_size=0。failure_modes [4/4] 断言真实传播。build-verify 220/220"
  source: "2026-12-16 Quadra 任务 / failure_modes"
  affects: [error-code-specificity]

- time: 2026-12-16T05:49:53
  kind: evidence
  summary: "2026-12-16: kv-example 中/英仍在描述修复前行为（send_response 发成功帧）。已改为：非 OK status 走错误帧路径，但显式 send_error 才能带消息。220/220"
  source: "2026-12-16 Quadra 任务 / docs"
  affects: [error-code-specificity]

- time: 2026-12-16T06:49:03
  kind: evidence
  summary: "2026-12-16: 错误帧消息未 NUL 终止，无消息时客户端读到残留字节。现始终终止。failure_modes 断言空串。221/221"
  source: "2026-12-16 Quadra 任务 / error frame"
  affects: [error-code-specificity]

- time: 2026-12-16T07:05:23
  kind: evidence
  summary: "2026-12-16: uvrpc_promise_all 的回调持有各 promise 指针，文档未写生命周期要求。已补 warning。220/220"
  source: "2026-12-16 Quadra 任务 / promise docs"
  affects: [error-code-specificity]

- time: 2026-12-16T07:18:07
  kind: evidence
  summary: "2026-12-16: uvrpc_request_free 是 no-op（request 为服务端栈值，无自有分配）。文档已写明。220/220"
  source: "2026-12-16 Quadra 任务 / request docs"
  affects: [error-code-specificity]

- time: 2026-12-16T07:55:17
  kind: evidence
  summary: "2026-12-16: uvrpc_server_register 重复（含大小写变体）返回 ALREADY_EXISTS，头文件已注明。220/220"
  source: "2026-12-16 Quadra 任务 / register docs"
  affects: [error-code-specificity]

- time: 2026-12-16T09:02:57
  kind: evidence
  summary: "2026-12-16: oneway 返回 OK 仅表示已入传输层；未连接/传输繁忙等错误已在头文件写明。223/223"
  source: "2026-12-16 Quadra 任务 / oneway docs"
  affects: [error-code-specificity]

- time: 2026-12-16T09:11:00
  kind: evidence
  summary: "2026-12-16: 并发配额满时 call 立即返回 RATE_LIMITED（不排队），过期请求先回收。223/223"
  source: "2026-12-16 Quadra 任务 / quota docs"
  affects: [error-code-specificity]
