---
id: deadline-sweep-index
title: "到期回调扫描：用活期限索引取代每次全扫 65536 槽"
category: decision
status: active
tags: [client, timeout, performance]
created: "2026-11-24T14:45:35"
updated: "2026-12-16T12:53:28"
---

<!-- compiled_truth -->
## Problem and criterion

`uvrpc_client_call_no_retry_internal()` calls `sweep_expired_pending()` on every call, and the default
`max_pending_callbacks = 1<<16`. Even with nothing expired it scans all 65,536 slots. callgrind showed the function
accounting for **96.9% of instructions** (200 tcp requests, 576M / 595M Ir); with the sweep disabled, tcp on the same
machine dropped from about 70 us to about 24 us. The failure criterion was fixed in advance: a median reduction
of ≥ 20% in an interleaved A/B of 5×100k on the same machine (greater than the recorded ~13% host drift).

## Fix (minimal mechanism)

Add two fields to `uvrpc_client_t`: `sweep_active_deadlines` (number of live deadlines) and
`sweep_min_deadline_ms` (earliest deadline; UINT64_MAX=none, 0=unknown, needs validation). All take/release slot
paths go through `pending_slot_take()` / `pending_slot_release()`, updating the index in O(1) on insertion, and
releasing the earliest entry sets the minimum to 0 to force a validation scan next time. The sweep entry point
first checks `active==0` or `min>now`, and only otherwise does the original full-ring scan, recomputing the minimum
during it; if a batch of 32 exits early, the minimum is set to 0. Semantics are unchanged: everything is still
unlinked before callbacks run, and callback reentrancy is still supported.

## Verification and evidence grade

- Negative control: make the sweep simply return → `call_timeout_test` reports 4 failures (the normal version is OK). This is the evidence that "the test can catch something".
- Regression: system allocator, Release, `UVRPC_BUILD_TESTS=ON`, ctest **206/206** pass.
- Measured (evidence grade: measured on this machine, interleaved A/B, not CI): old 75.03 us → new 27.76 us, median -63%;
  interleaved with gRPC in the same session, 27.98 vs 72.04 us (2.57x), peak RSS 3,180 vs 11,488 KiB (3.6x).
- Not adopted: the `uv_try_write` fast path measured only about 5% on its own and adds partial-write/ownership complexity, so by Occam no second mechanism is stacked on.
- Not run: CI runner numbers; this machine is a virtualized shared sandbox (load once reached 16 and gRPC spread was 3.6x), so that run was discarded.


## Timeline

- time: 2026-11-24T14:45:35
  kind: decision
  summary: "Created this page: 到期回调扫描：用活期限索引取代每次全扫 65536 槽"
  source: "2026-11-24 callgrind + interleaved A/B"
  affects: [deadline-sweep-index]

- time: 2026-11-24T14:45:35
  kind: decision
  summary: "记录 sweep 索引修复的判据、负控与实测收益"
  source: "2026-11-24 src/uvrpc_client.c + docs/guide/benchmark.md"
  affects: [deadline-sweep-index]

- time: 2026-11-24T14:45:35
  kind: evidence
  summary: "callgrind: sweep_expired_pending 占 96.9% 指令；关掉后 70→24 us；交错 A/B 修后 -63%"
  source: "2026-11-24 valgrind callgrind + /tmp/opencode/perf_nosweep"
  affects: [deadline-sweep-index]

- time: 2026-11-24T14:45:35
  kind: evidence
  summary: "负控：sweep 直接 return 时 call_timeout_test 4 项失败；修复后 ctest 206/206 通过"
  source: 2026-11-24 build-grpc ctest
  affects: [deadline-sweep-index]

- time: 2026-12-15T15:20:22
  kind: decision
  summary: "批量清扫路径（一次 sweep 收集满 UVRPC_SWEEP_BATCH=32 后重启扫描）现已由 tests/call_timeout_test.c 场景 4 覆盖：40 个过期槽位必须全部回调为 TIMEOUT。变异负控（批次满后提前返回）让该场景 3 条断言变红。"
  source: "2026-12-15 Quadra 任务 / call_timeout_test"
  affects: [deadline-sweep-index]

- time: 2026-12-16T09:18:44
  kind: evidence
  summary: "2026-12-16: get_pending_count 含已过期未回收的槽位，非存活信号；头文件已注明。223/223"
  source: "2026-12-16 Quadra 任务 / pending count docs"
  affects: [deadline-sweep-index]

- time: 2026-12-16T12:53:28
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [deadline-sweep-index]
