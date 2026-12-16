---
id: pending-buffer-as-concurrency-control
title: "并发限流：无锁三层拒绝（槽位满 / max_concurrent / 传输背压）"
category: decision
status: active
tags: [concurrency, backpressure, client]
created: "2026-09-28T17:15:24"
updated: "2026-12-16T13:17:57"
---

<!-- compiled_truth -->
All rate limiting is a **synchronous return value**, not a wait queue. Because zero threads / zero locks ([[zero-threads-locks-globals]]) means "suspend and wait when full" has nowhere to live in this model: blocking would freeze the event loop. So the policy is uniformly **fail fast, handing the decision back to the caller**.

## Three independent layers of rejection (state as of 2026-09-29)

| Trigger | Return code | Criterion |
|---|---|---|
| In-flight requests exceed quota | `UVRPC_ERROR_RATE_LIMITED` | `max_concurrent > 0 && current_concurrent + n > max_concurrent` — **checked in both single and batch calls** (`src/uvrpc_client.c:463-468`, `:645-649`) |
| Callback slot collision | `UVRPC_ERROR_CALLBACK_LIMIT` | `pending_callbacks[idx]` occupied by an active entry (single `:484-490`, batch `:676-681`) |
| Transport backpressure | `UVRPC_ERROR_TRANSPORT_BUSY` | `uvbus_send()` returns `UVBUS_ERROR_BUFFER_FULL` (`:517-520`, oneway `:594-596`) |

The three layers were decoupled in `e231041 → b06a903` (before 2026-09): a slot is a **routing resource**, the concurrency allowance is a **semantic quota**, and buffer full is a **transport capability**. The first layer's "false full" (modulo collision) is covered in [[ring-buffer-over-uthash]]. The third layer reports an error instead of flushing, for the same reason as the first sentence: do not block.

Quota semantics (now consistent with the docs): `current_concurrent` counts requests that **have registered a callback and are awaiting the final response**. oneway does not register a slot, so it is neither counted nor subject to the quota. A batch is decided as a whole: when over quota, not a single frame is sent. A send failure rolls back the slot and reclaims the count, **checking ownership before rollback** (`pending_callbacks[idx]->msgid == msgid`), because INPROC/SAMELOOP can complete the entire round trip synchronously inside `uvbus_send()`, and the slot may already have been released by response handling.

The server has an isomorphic rejection of its own: when the connection count hits the limit it answers directly with an error response frame (`src/uvrpc_server.c:78-97`). Passing 0 or a negative `max_clients` is clamped to the default 1024 at `src/uvrpc_server.c:259`; **an unlimited mode does not exist**.

## Fields deleted on 2026-09-29 as "misnamed"

During review, six write-only configuration/state fields were confirmed: users assumed the switch worked while it did nothing. The maintainer decided to treat them as "delete useless API", and all were removed:

- `uvrpc_config_t`: `performance_mode`, `pool_size`, `timeout_ms`, `pump_interval` and their four setters (`uvrpc_config_set_performance_mode/set_pool_size/set_timeout/set_pump_interval`), along with the `uvrpc_perf_mode_t` enum and `UVRPC_DEFAULT_POOL_SIZE`.
- `uvrpc_client_t`: `performance_mode`, `in_callback`, `generation`, `timeout_ms`, `batching_enabled`, `batch_size`, `max_batch_size`, `pump_interval`, `pump_timer`, `send_pending`.
- `pending_callback_t`: `generation`, `method`, `poll_timer`, `is_polling`, `last_activity`, `client` — the entry shrank from 208B to 24B (see [[ring-buffer-over-uthash]]).
- The `STREAM_TIMEOUT_MS` macro, `start_pump_timer()`, `pump_timer_callback()`.
- `uvbus_config_t`'s `timeout_ms` / `enable_timeout` and `uvbus_config_set_timeout()` / `_set_timeout_enabled()` (the bus layer did not read them either; Test 13 of `tests/uvbus_test.c` existed solely to test these two setters and was deleted with them).

Kept and actually effective: `max_concurrent` (quota), `max_pending_callbacks` (routing table capacity, power of two), `max_clients`, `msgid_offset`, `max_retries` (the synchronous resend loop in `uvrpc_client_call` `:532-...`, which does read it).

**A latent hazard removed along the way**: `pump_timer` was never `uv_timer_init()`ed, yet `start_pump_timer()` would `uv_timer_start()` it on the oneway path — as soon as a user set `pump_interval` to non-zero, that was a libuv call on an uninitialized handle (UB). Deleting the field made that path disappear; it was not fixed separately.

## If it were to be reimplemented

Timeouts are caller semantics: `uvrpc_async_*` starts a `uv_timer` from an explicit `timeout_ms` argument (`timeout_ms == 0` means no timeout), and `_sync` and the `_all`/`_any` generated wrappers all go through it. If an RPC-level timeout is wanted, it should be built on that existing mechanism rather than attaching another unread field to config. Auto-batching is the same: what is needed is wiring `uvrpc_client_call_batch` to a real flush timer, after thinking through "when does a slot count as occupied".

## Interaction with streaming

A slot is released only when the **last frame** (`type=1`) arrives (`src/uvrpc_client.c:194-199`); `type=2` (ResponseMore) keeps the slot. So a long Stream holds one callback slot and one quota place for its whole duration, and streaming concurrency is really bounded by `max_pending_callbacks`. For the protocol-side semantics see [[minimal-rpcframe-schema]].


## Timeline

- time: 2026-09-28T17:15:24
  kind: decision
  summary: "Created this page: 并发限流：无锁三层拒绝（槽位满 / max_concurrent / 传输背压）"
  source: "git e231041 → b06a903 (2026-02-19) + src/uvrpc_client.c:525-558, 705-730 现状核对"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-09-28T17:15:24
  kind: note
  summary: "2026-09-28 核对：三层拒绝已解耦；generation 防回绕机制从未递增，属未完成的空壳"
  source: "src/uvrpc_client.c:74,205,286,534,548 全量 grep"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-09-29T00:34:09
  kind: decision
  summary: "补齐 compiled_truth：三层拒绝的真实接线、send_pending 无人读、current_concurrent 只在批次路径递增导致漂移"
  source: brain update-truth
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-09-29T02:25:38
  kind: note
  summary: "第五、六处只写字段：config->pool_size 从未被任何代码读取（无连接池实现）；config->timeout_ms 只在 src/uvrpc_client.c:282 复制进 client->timeout_ms，该字段此后无读取点，RPC 路径不存在超时执行（只有 uvrpc_async_* 用显式入参起 uv_timer）。已同步修正 include/uvrpc.h 的字段与 setter 文档注释，以及 max_clients '0 = unlimited'、max_pending_callbacks 默认值写错的两处注释"
  source: "2026-09-29 文档审计：grep timeout_ms/pool_size 全量核对 src + include"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-09-29T03:57:16
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "2026-09-29 修复：删除只写字段、配额改为两路径一致（实测 105/105 + demo 1000 请求 99 次退避重试）"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-09-30T09:16:07
  kind: decision
  summary: "新增请求截止时间（timeout_ms，默认 30s，0 关闭）：待回调槽位带 deadline，过期后归还并以 UVRPC_ERROR_TIMEOUT 通知。**清扫只在取出槽位时触发（即配额检查之前），没有 per-client 定时器** —— 契约是'通知不迟于该客户端的下一次调用'，空闲客户端不会被打断。取舍：定时器会让 uvrpc_client_free 必须走异步句柄关闭（不泵 loop 就关 loop 会拿到 UV_EBUSY），那个生命周期语义比及时通知更难改回来"
  source: "tests/call_timeout_test.c；实测诊断：发完请求空转 400ms 回调不触发，下一次调用才补报 (2026-09-30)"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-09-30T09:16:29
  kind: evidence
  summary: "缺陷（已修）：pending 槽位只在响应到达时释放，而客户端**没有任何超时/过期/清扫机制**（grep timeout|expire|reap 在 uvrpc_client.c 全空）。UDP 丢一个响应 → 该槽位占住直到客户端断开；累积到配额后表现为 UVRPC_ERROR_RATE_LIMITED，与原因毫无关联。表本身是固定容量环形缓冲（max_pending_callbacks），所以泄漏有上界，但后果是客户端逐渐不可用。另：UVRPC_ERROR_TIMEOUT = -5 早已存在且异步层（uvrpc_async_all/any）在用 —— 不需要新增错误码"
  source: "src/uvrpc_client.c:151（唯一回收路径）、grep 确认无清扫机制；include/uvrpc.h:55 (2026-09-30)"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-09-30T09:39:25
  kind: reversal
  summary: "被删除的 `uvrpc_config_set_timeout` 已以**同名、不同签名**加回（`uint64_t` → `int`），并且这次真的生效。旧版本在 2809d4e「只写旋钮清理」里被删，理由是能设不生效——那条判断当时是对的（当时确实没有清扫逻辑）。今天的区别不在名字，在于清扫逻辑存在了：所以「字段是死的」≠「字段不该存在」，判断依据是行为有无，不是引用数"
  source: "git show 70f1ca8:include/uvrpc.h:267,420；git log -S uvrpc_config_set_timeout（2026-09-30）"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-10-09T12:31:13
  kind: note
  summary: "重试的失败码现在是服务端给的 error_code（不是库造的 UVRPC_ERROR）：uvrpc_async_retry / retry_with_backoff 用 UVRPC_OK 只在 call 完成且 error_code 为 0 时返回，否则回传最后一次失败的 status 或 error_code。调用方得以区分被拒绝与服务端回答了一个错误"
  source: "src/uvrpc_async.c, 2026-10-09"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-12-16T01:11:01
  kind: evidence
  summary: "2026-12-16: 批次中途注册失败（环只剩 1 槽、配额调高）现已由 backpressure 覆盖，必须返回 UVRPC_ERROR_CALLBACK_LIMIT 而非 OK；变异（return→continue）后测试变红。build-verify 220/220。提交 920bc81"
  source: "2026-12-16 Quadra 任务 / backpressure"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-12-16T01:53:15
  kind: evidence
  summary: "2026-12-16: 公开入口 uvrpc_client_call_no_retry 此前零测试覆盖，现由 refusals 在五条传输上钉住「一次调用一帧一响应」，并验证 max_retries=3 时成功调用不重试。build-verify 220/220"
  source: "2026-12-16 Quadra 任务 / refusals"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-12-16T02:27:39
  kind: evidence
  summary: "2026-12-16: 流式响应两个谓词现已钉住（中间片 more=1/end=0，末片反之），变异为恒 0 时变红；改成 ==1 的变异在 Release 下因编译器合并比较而不可见。build-verify 220/220"
  source: "2026-12-16 Quadra 任务 / review_wire_regressions"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-12-16T10:28:10
  kind: note
  summary: "批次路径也必须先 sweep 过期槽位再查配额：只查配额时，已过期但仍占额度的请求会让整批被 RATE_LIMITED 拒绝，而实际没有在途请求（单次路径早已如此）。call_timeout 场景 6 钉住。"
  source: "src/uvrpc_client.c uvrpc_client_call_batch + tests/call_timeout_test.c"
  affects: [pending-buffer-as-concurrency-control]

- time: 2026-12-16T13:17:57
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [pending-buffer-as-concurrency-control]
