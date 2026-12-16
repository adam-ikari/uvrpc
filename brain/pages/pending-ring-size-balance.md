---
id: pending-ring-size-balance
title: "ring 默认值：按并发上限取 1,024 槽，内存降而延迟不变；CI 守住优势"
category: decision
status: active
tags: [memory, performance, ci]
created: "2026-11-24T15:16:07"
updated: "2026-12-16T13:17:57"
---

<!-- compiled_truth -->
## Balance criterion

The default `UVRPC_MAX_CONCURRENT_REQUESTS = 100`, while the ring default used to be `1<<16` (512 KiB) — 655 times the concurrency limit in idle memory per client. Failure criterion: after shrinking the ring, the median latency of an interleaved same-machine A/B must not get worse (host noise is about 13%; only a larger difference counts as a regression), and peak RSS must go down.

## Measured (evidence level: same-machine interleaved A/B, not CI)

`1<<16` → `1<<10` (512 KiB → 8 KiB): median latency 25.57 vs 26.21 us (the 2.5% difference is within noise, judged no difference), peak RSS 3,184 → 2,676 KiB (about 508 KiB less, 16%). On the gRPC side the same-machine peak RSS is 11,788 KiB vs UVRPC's 2,672 KiB, roughly 4.4x lower. On the latency side, the earlier sweep-index fix had already taken the bulk of the gain; see [[deadline-sweep-index]]. Semantic change: raising `max_concurrent` to around a thousand or more now requires raising the ring explicitly, otherwise a slot collision returns CALLBACK_LIMIT; the docs say so.

## CI gate

`benchmark.yml` installs the gRPC C++ toolchain, builds both sides with the same Release / system allocator / debug-OFF flags, runs `compare_grpc.sh 100000 5` and writes the table into the step summary. `check_grpc_comparison.py` fails on a missing side, spread > 2.0x, UVRPC median latency higher than gRPC's, or UVRPC peak RSS higher than gRPC's. Negative controls: a contended run with 3.6x spread was rejected; setting UVRPC latency to 999 us or RSS to 99999 KiB was rejected by the respective gate. The gate is a relative, single-machine criterion and publishes no absolute numbers; a spread above 2.0x indicates host contention and calls for a rerun, not a regression verdict. Details in [[grpc-comparison-benchmark]].


## Timeline

- time: 2026-11-24T15:16:07
  kind: decision
  summary: "Created this page: ring 默认值：按并发上限取 1,024 槽，内存降而延迟不变；CI 守住优势"
  source: "2026-11-24 交错 A/B + benchmark.yml"
  affects: [pending-ring-size-balance]

- time: 2026-11-24T15:16:07
  kind: decision
  summary: "记录 ring 内存/延迟平衡与 CI 门禁口径"
  source: "2026-11-24 benchmark.yml + check_grpc_comparison.py"
  affects: [pending-ring-size-balance]

- time: 2026-12-16T13:17:57
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [pending-ring-size-balance]
