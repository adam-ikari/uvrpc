---
id: error-code-specificity
title: "裸 UVRPC_ERROR 一律换成语义匹配的具体错误码"
category: decision
status: active
tags: [diagnostics, api, error]
created: "2026-11-25T15:51:39"
updated: "2026-12-16T12:55:31"
---

<!-- compiled_truth -->
## Problem and criterion

`src/` had 15 bare `return UVRPC_ERROR;` sites, so callers could only know "something failed", not why. The enum already has specific codes like `ALREADY_EXISTS` / `INVALID_STATE` / `INVALID_PARAM` / `IO`, with matching text in `uvrpc_strerror()`. The clearest omission was duplicate registration in `uvrpc_server_register()`: `server.c:365` already returned `ALREADY_EXISTS` for the same situation, while `server.c:427` returned the bare error.

Criterion: replace all 15 with semantically matching specific codes; existing tests must not fail because they relied on the old values (if a real consumer exists, stop and report); any new test must be able to catch "falling back to the bare error" as a negative control.

## Mapping

- `uvrpc_server.c` duplicate registration → `UVRPC_ERROR_ALREADY_EXISTS`
- `!ctx->is_running` in `uvrpc_async.c` → `UVRPC_ERROR_INVALID_STATE`
- `uv_timer_init` / `uv_async_init` failures in `uvrpc_async.c` / `uvrpc_primitives.c` → `UVRPC_ERROR_IO` (underlying handle resource failure)
- `start_frame()` failure in `uvrpc_flatbuffers.c` → `UVRPC_ERROR_IO`; `verified_root()` failure → `UVRPC_ERROR_INVALID_PARAM` (the received frame is not a valid flatbuffer)
- The three encoding failures in `uvrpc_client.c` → **pass through** the return code of `uvrpc_encode_request()` instead of flattening it into a generic error

Only return codes in `src/` change; the enum, wire format, public API and the behaviour of the 5 transports do not. Error code values are stable, so the ABI is unchanged.

## Verification

- Negative control: revert duplicate registration's `ALREADY_EXISTS` to bare `UVRPC_ERROR` → `failure_modes` reports 1 FAIL; passes once restored.
- `failure_modes.c` gains `case_local_error_codes()`: assertions on specific codes for duplicate registration, a call outside an async block, a NULL client, and bad-frame decoding.
- Full run 207/207 pass; no test depended on the old return codes.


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

- time: 2026-12-16T12:55:31
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [error-code-specificity]
