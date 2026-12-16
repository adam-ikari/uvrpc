---
id: ci-full-archive-link-gate
title: "发布资产要有链接门禁：只查两个符号不够"
category: decision
status: active
tags: [ci, release, quality]
created: "2026-11-25T16:36:14"
updated: "2026-12-16T12:51:05"
---

<!-- compiled_truth -->
## Blind spot and criterion

`libuvrpc_full.a` is the main release asset, but no target in the repo actually links it: the DSL demos only `add_dependencies(uvrpc_merged)` (build order) and link `uvrpc`. The `default-allocator` job originally only used `nm` to check two symbols, `uv_random` and `_mi_random_init`. Criterion: build an archive missing a third object (`uvrpc_strerror.c.o`); the gate must fail, otherwise the check cannot prove the release asset is usable.

Negative-control result: the archive missing `uvrpc_strerror` **passed** the two-symbol check (both target symbols were present), yet `cc ... broken.a` reported `undefined reference to uvrpc_strerror`. So the old gate did not constitute link verification.

## Fix

The `Verify merged archive` step of the `default-allocator` job keeps the two `nm` checks (still useful for locating historical drops) and adds a real link-and-run step: compile a small program calling `uvrpc_strerror()` and `uvrpc_allocator_get_name()`, link only `libuvrpc_full.a` with no `-luv/-lflatcc/-lmimalloc`, then run it and validate the output. The CI path needs `-Iinclude -Ideps/libuv/include -Ideps/flatcc/include` — the first attempt omitted the libuv include, CI went red, green after adding it. That the header depends on external `uv.h` is part of the release contract (users supply libuv themselves), not a defect.

Verified locally with the same CI script: the good archive prints `full archive links, runs and is self-contained`, the bad one fails at link time and is caught by the gate; CI run 45576662472 was all green and the step actually executed.

## Other jobs checked (unchanged)

The last fuzz run actually executed 47,177,625 runs in 61 seconds, so it is not idle; ASan/UBSan run all tests; the debug-logging macro is a compile-time `fprintf` switch with no separate runtime branch, so compiling without running cannot miss logic; the performance job in `ci.yml` only prints numbers, but `benchmark.yml` already has a real gate. These have no negative-control evidence of the same grade, so they are left alone.

Related: [[build-distribution-breakage]], [[one-dist-dir-many-configs]].


## Timeline

- time: 2026-11-25T16:36:14
  kind: decision
  summary: "Created this page: 发布资产要有链接门禁：只查两个符号不够"
  source: 2026-11-25 ci.yml negative control
  affects: [ci-full-archive-link-gate]

- time: 2026-11-25T16:36:14
  kind: decision
  summary: "记录 full archive 门禁盲区、负控与修法"
  source: "2026-11-25 ci.yml + archnoke 负控"
  affects: [ci-full-archive-link-gate]

- time: 2026-11-25T16:36:14
  kind: evidence
  summary: "负控：删 uvrpc_strerror.c.o 的 archive 通过两符号 nm 检查但链接失败；改为链接+运行后好/坏都正确判定"
  source: "2026-11-25 /tmp/opencode/archnoke + CI run 45576662472"
  affects: [ci-full-archive-link-gate]

- time: 2026-12-16T12:51:05
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [ci-full-archive-link-gate]
