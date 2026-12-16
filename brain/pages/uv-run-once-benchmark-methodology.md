---
id: uv-run-once-benchmark-methodology
title: "性能数字的测量前提：顺序 ping-pong + UV_RUN_ONCE + 日志必须 OFF"
category: concept
status: active
tags: [benchmark, measurement, methodology]
created: "2026-09-28T17:15:24"
updated: "2026-12-16T13:30:10"
---

<!-- compiled_truth -->
## What these numbers measure

The "throughput" in the documentation tables is **the reciprocal of sequential ping-pong (single request in flight) round-trip latency**, **not pipelined throughput**. Citing it as concurrent throughput is a misreading. SAMELOOP and INPROC are essentially tied (1.00 µs vs 1.02 µs on a CI runner) as evidence that the fast path adds no overhead, not as a claim of "faster than INPROC".

**The current baseline comes from CI**, not from some developer machine: the `Benchmark` workflow runs 50,000 round trips per transport on a GitHub Actions `ubuntu-latest` runner (run `36527761470`) — SAMELOOP 1.00 µs, INPROC 1.02 µs, IPC 10.76 µs, UDP 20.10 µs, TCP 20.08 µs; in the same batch, 1,000,000-iteration stress gave SAMELOOP 0.97 µs. Absolute values change on another machine (the same build is about 2.5–3.2 µs in-process on a 5800H laptop), so any citation must state its measurement source. Stop writing "some machine"'s numbers into the docs as a baseline — that is how the previous ~4.9 µs / ~205,000 req/s came about: it was off by roughly a factor of two from the real value of the same build, and had been copied into 9 files.

## Measurement prerequisites (four; without any one, the numbers do not hold)

1. **Pump with `UV_RUN_ONCE`, not busy polling**. `pump_until()` (`benchmark/perf_benchmark.c:60-72`) loops `uv_run(loop, UV_RUN_ONCE)` while `received < target`: the thread blocks until events are ready (real libuv usage), and each response triggers recv_cb after which `uv_run` returns, so termination is guaranteed. **Historical lesson**: the earlier `uvrpc_benchmark` hung precisely because of a wrong pump, and was replaced wholesale by `perf_benchmark`. When writing a new benchmark, do not go back to `UV_RUN_DEFAULT` with a counter exit, and do not busy-poll.
2. **Debug logging must be OFF, and the benchmark refuses to emit numbers itself**. `perf_benchmark.c:91` has a hard guard: when compiled with `UVRPC_DEBUG`/`UVBUS_DEBUG` it reports "numbers NOT valid, rebuild with -DUVRPC_DEBUG_LOGGING=OFF". The trace macros write to stderr per frame (`include/uvrpc.h:30-31`, `include/uvbus.h:34-35`), enough to swamp a 1 µs round trip. **This guard is part of "the numbers are valid"; do not bypass it.**
3. **Warmup separated from timing**: `WARMUP_REQUESTS` (`perf_benchmark.c:53`, 1000) are not counted; after start/connect, 10 and 50 `UV_RUN_NOWAIT` turns settle the loop (`:141`, `:150`) before timing begins.
4. **The deadline is derived from the host's measured rate, not an assumed per-request cost** (`:182-188`): `num_requests × measured us/req during warmup × 4 / 1000 + 10000` ms, and it aborts early with `measure stalled` only after `stall_limit_ms` (default 5s, from `UVRPC_BENCH_STALL_MS`) of no progress — distinguishing "hung" from "merely slow". Both can be overridden by environment variables (`UVRPC_BENCH_BUDGET_MS` / `UVRPC_BENCH_STALL_MS`). **The old formula** `requests/10 + 10000` implied "round trip ≤ 0.1 ms"; on a virtualized host TCP at ~0.4 ms/req would be misjudged as a timeout, and a 50,000-request run died before printing anything. **Do not go back to that assumption when writing a new benchmark.**

## Structural and workload prerequisites

- **All transports share one single-threaded loop** (`:136-141`): INPROC/SAMELOOP must, and TCP/IPC also hold since the server recv_cb runs on the same loop. That is, the "5 peer transports" (see [[uvbus-transport-abstraction]]) are peers on one loop in the benchmark, not across threads.
- The payload is fixed at **8 bytes** (`uint8_t payload[8]`), method `"echo"`, default transport `inproc`.
- Build prerequisites: Release + **system allocator** (the criterion of `benchmark.yml` and `ci.yml`), otherwise mimalloc and allocator differences leak into the comparison.

## Reproduction

```bash
./scripts/setup_deps.sh
cmake -S . -B build -DUVRPC_ALLOCATOR_DEFAULT=system -DCMAKE_BUILD_TYPE=Release \
      -DUVRPC_DEBUG_LOGGING=OFF
cmake --build build -j$(nproc) --target perf_benchmark
./dist/bin/perf_benchmark 50000 <transport>
```

The CI `Benchmark` workflow samples each transport 5 times (100000 requests each), takes the median, and writes the result plus all samples into the job log and the step summary (both places, so `gh run view --log` can retrieve them without scraping the rendered run page). Two runs of the same commit on the same runner can still drift as a whole: on 2026-11-23 on `runnervm0hi8g`, run `45202631217` of `b263be3` reported SAMELOOP 16.57 us and UDP 33.12 us, while run `45204459868` reported 15.25 us / 30.19 us, with all five transports moving the same direction. A few percent across runs must not be attributed to code alone; first check whether all transports moved together, then rerun.

The CI gate therefore compares neither absolute latency nor **cross-family ratios**: `benchmark/check_baseline.py` reads the single `benchmark/baseline.json` and compares only within-family ratios — INPROC/SAMELOOP (in-process family), IPC/TCP and UDP/TCP (socket family) — with a 50% tolerance; spread ≤ 2.0x and an absolute SAMELOOP ceiling of 100 us catch only global collapse. Across three CI runs (EPYC 7763 / Xeon 6975P-C / EPYC 9V45) the within-family ratios landed at 0.989–1.020, 0.564–0.598, 1.023–1.104 respectively, while cross-family SAMELOOP/TCP ranged 0.033–0.104 — the former is a library property, the latter a hardware property. A new CPU does not block CI; its medians are recorded in `benchmark/cpu-records/` for the record and do not take part in the verdict. Negative controls verified: setting TCP to 60 us pushes IPC/TCP 66.5% off and is rejected, setting IPC to 40 us pushes it 250% off and is rejected, and spread 2.5x or a missing TCP are both rejected.

A second real CI run `45334503316` on an Intel Xeon 6975P-C pushed UDP/TCP and SAMELOOP ratios 33.5% / 34.2% off, showing that relative cost drifts more across CPU architectures than within one; a 25% threshold was too tight. The ratio tolerance is now 50%, with the absolute ceiling still 3x. An 84% single-transport UDP shift is still rejected.

The first real CI gate run `45308573879` was rejected by the absolute ceiling: under the same runner name `runnervm0hi8g` the CPU changed from 9V45 to 9V74 and SAMELOOP rose from 15.84 us to 27.71 us (1.75x), while the four ratio shifts peaked at 15.2%. Hence the thresholds were widened to 50% ratio and 3x absolute; the gate catches order-of-magnitude anomalies and single-transport relative regressions, and does not claim to catch 5% changes.

**The zero-initialization trap for loops that have not run IPC/SAMELOOP**: libuv 1.47's `uv_loop_init()` preserves `loop->data`, so a non-zeroed `uv_loop_t` makes these two transports fail to start — see [[loop-data-registry-over-global-hash]].


## Timeline

- time: 2026-09-28T17:15:24
  kind: decision
  summary: "Created this page: 性能数字的测量前提：顺序 ping-pong + UV_RUN_ONCE + 日志必须 OFF"
  source: "git b404542, 1d8ac59 + benchmark/perf_benchmark.c:40-70"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-09-29T00:27:42
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "benchmark/perf_benchmark.c 逐行核对（:9 / :52-62 / :66-71 / :118-150）+ README 性能表"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-09-29T03:57:31
  kind: decision
  summary: "测量预算不再假设每请求成本：由预热 1000 请求的实测速率推（4x + 10s 余量），并加 stall_limit_ms（默认 5s 无进展判为卡死，报 'measure stalled'）。UVRPC_BENCH_BUDGET_MS / UVRPC_BENCH_STALL_MS 可覆盖。旧写法 requests/10+10000 隐含 ≤0.1ms/req，在虚拟化主机上 TCP ~0.4ms/req 会误判超时"
  source: "2026-09-29 实施 + 实测：perf_benchmark 50000 tcp 与 100000 inproc 均正常收尾"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-09-29T05:50:17
  kind: evidence
  summary: "性能表改用 CI 数据（GitHub Actions ubuntu-latest runner，run 36527761470 / commit 9c9aa24）：SAMELOOP 1.00 µs、INPROC 1.02 µs、IPC 10.76 µs、UDP 20.10 µs、TCP 20.08 µs，1M 压测 SAMELOOP 0.97 µs。旧的 ~4.9 µs/~205,000 req/s（作者 5800H 笔记本）在同一构建上实测只有 ~2.5–3.2 µs，即旧表把数字记小了约一倍"
  source: "gh run 36527761470；本机复测 12 核 5800H（load 2.58）(2026-09-29)"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-09-29T06:38:01
  kind: decision
  summary: "结论按 2026-09-29 的代码与 CI 数据重写：删掉 ~4.9 µs 旧数字，并修正第 4 条测量预算（早已改成按预热速率推算，compiled_truth 还停留在旧写法）"
  source: "benchmark/perf_benchmark.c:53,60,72,91,141,150,160-188 逐行核对；gh run 36527761470 (2026-09-29)"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-09-29T06:38:08
  kind: reversal
  summary: "反转：性能基线不再是'作者开发机的 ~4.9 µs / ~205,000 req/s'，改用 Benchmark 工作流在 CI runner 上的实测值（run 36527761470）。同时发现 compiled_truth 第 4 条还写着旧的固定 deadline 公式，而代码自 b7f9961 起已改为按预热速率推算 —— 结论与代码不符，本次一并改正"
  source: "gh run 36527761470；benchmark/perf_benchmark.c:182-188 复核 (2026-09-29)"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-09-29T08:24:02
  kind: decision
  summary: "UDP 语义定了：不加重传机制（那会污染被测的往返延迟），改为如实标注。perf_benchmark 在跑 udp 前往 stderr 打印一段说明——丢包表现为运行中止（measure stalled）而非吞吐下降，所以跑完的 UDP 运行只说明链路没丢包；参考表 7 处的 UDP 行统一标注仅本机"
  source: "实测：stderr 提示出现、CI 的 grep 解析不受影响 (2026-09-29)"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-09-30T14:19:22
  kind: reversal
  summary: "**参考表数字全部按 CI 实测重写**（2026-09-30）。此前文档声称 SAMELOOP 1.00 µs / ~1,000,000 req/s 并标注'measured on a CI runner'，而 CI 5 次 100k 采样的中位数是 **16.42 µs / ~61,000 req/s** —— 差 16.4 倍，且相对排序也不符（旧表把 SAMELOOP 列为最快，实测与 INPROC 持平；TCP 与 UDP 实测持平）。**关键测量事实：同一次 run 内 5 个样本离散度约 1.0x，但不同 CI runner 之间差 2.2 倍**（同一份代码相邻两次 run 得 35.84 µs 与 16.42 µs）。所以单次采样连判断'改动有没有让性能变慢'都做不到，必须取中位数。基准工作流已改为每传输采样 5 次 × 100k 请求，报 min/中位/max 与 max/min 比值，原始样本进 job log"
  source: "Benchmark workflow run 36726393370（CI，实测数据）；对照 run 36711203308（35.84 µs）（2026-09-30）"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-10-01T06:54:11
  kind: evidence
  summary: "**验收套件的端口抖动根因不是 TIME_WAIT，而是测试自己硬编码端口**：六个场景原先用 45191/45192、47721、47831-47833、47960-47963、48081-48082、48300-48302。实测与既有测试文件**无端口重叠**，但 ASan 下五次全量跑有一次失败，随后连过四次 —— 说明是运行时占用而非文件间冲突。修法：新增 tests/acceptance/free_port.h，bind 到端口 0 再 getsockname 读回内核分配的端口（六个场景共用一份实现，不各写一遍）。根治本可以做在库上——服务端暴露绑定后的实际地址——但那要给三个 socket 传输加读回逻辑并新增公开 API，超出'修复抖动'的范围，且抖动只影响测试不影响用户。修后 ASan 下连跑三次全量 115/115"
  source: "tests/acceptance/free_port.h；端口重叠排查：grep 全部测试端口无交集（2026-09-30）"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-10-09T01:11:41
  kind: evidence
  summary: "库里发现的反模式不止 benchmark：src/uvrpc_async.c 与 src/uvrpc_primitives.c 曾用 UV_RUN_DEFAULT 做等待，在任何持有 socket 句柄的传输上永不返回。已全部改为 UV_RUN_ONCE，并加 tests/acceptance/await_span.c 守住"
  source: "src/uvrpc_async.c, src/uvrpc_primitives.c, 2026-10-09"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-10-17T18:24:15
  kind: note
  summary: "同一族语义的测试侧推论：在测试里等一个事件（FIN、EOF、回调）到达，不要用固定轮数的 UV_RUN_NOWAIT——它无论有没有事发都会立刻返回，N 轮可能在事件到达前就跑完（实测 400 轮 NOWAIT 会在 loopback 的 FIN 之前耗尽，于是\"对端没被告知\"变成假红）。要么用墙钟预算轮询（while (now_s() < end) uv_run(NOWAIT)），要么用会阻塞的 UV_RUN_ONCE。墙钟预算的额外好处：修前烧满预算、修后立刻返回，耗时本身就是判据（tcp_capacity 5.1s vs 2.6s）。"
  source: "2026-10-17 tests/acceptance/tcp_capacity.c + client_sees_close.c"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-23T23:34:20
  kind: decision
  summary: Record current 5-sample workflow and same-commit cross-run drift
  source: 2026-11-23 CI runs 45202631217 and 45204459868
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-23T23:34:20
  kind: evidence
  summary: "Same commit b263be3 on same runner differed ~13% across two consecutive benchmark runs; all five transports moved together, so a few percent cross-run delta is machine noise"
  source: "2026-11-23 gh run 45202631217 and 45204459868 (runnervm0hi8g)"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T09:18:03
  kind: decision
  summary: CI benchmark gate uses ratios to SAMELOOP plus loose absolute ceiling
  source: "2026-11-24 benchmark/check_baseline.py + runs 45202631217/45204459868"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T09:18:03
  kind: evidence
  summary: "Added CI benchmark gate: 5 transports present, spread <=2.0x, per-transport/SAMELOOP ratio within 20% of baseline, SAMELOOP absolute <=1.5x baseline"
  source: "2026-11-24 benchmark/check_baseline.py, baseline.json, docs/guide/benchmark.md"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T13:31:56
  kind: decision
  summary: Widen benchmark thresholds after real CI run exposed host CPU drift
  source: 2026-11-24 gh run 45308573879
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T13:31:56
  kind: evidence
  summary: "Real CI gate failed on host CPU drift: same runner name, different CPU, 1.75x absolute latency while ratios stayed within 15.2%; widened thresholds to 25% ratio and 3x absolute"
  source: 2026-11-24 gh run 45308573879
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T13:33:50
  kind: decision
  summary: Correct regression examples for widened threshold
  source: 2026-11-24 benchmark/check_baseline.py recheck
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T13:44:07
  kind: decision
  summary: "Widen ratio gate to 50% after Intel runner showed 34% cross-host drift"
  source: 2026-11-24 gh run 45334503316
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T13:44:07
  kind: evidence
  summary: "Second real CI run on Intel Xeon drifted 34% in UDP/TCP ratios; ratio tolerance widened to 50% while 84% single-transport regression still fails"
  source: 2026-11-24 gh run 45334503316
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T16:54:03
  kind: decision
  summary: "按'sweep 索引改变相对成本'规则重录 baseline：run 45359431694，SAMELOOP 15.84→0.92 us，IPC/TCP/UDP 相对 SAMELOOP 比值升到 12/22/22"
  source: "2026-11-24 benchmark/baseline.json + Benchmark workflow run 45359431694"
  affects: [deadline-sweep-index]

- time: 2026-11-24T16:54:03
  kind: evidence
  summary: "新 CI runner EPYC 7763（旧 baseline 为 EPYC 9V45）：sameloop 0.92 / inproc 0.91 / ipc 11.42 / udp 20.55 / tcp 20.08 us，spread 均 ≤1.1x；用新 baseline 复跑 check_baseline.py 全绿"
  source: "2026-11-24 gh run view 45359431694 + 本地 check_baseline.py"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-25T10:11:15
  kind: decision
  summary: "baseline 改为每 CPU 一份（benchmark/baselines/），checker 从 CPU 行选型，未知 CPU fail-closed；删除单一 benchmark/baseline.json"
  source: "2026-11-25 run 45527982445 跨 CPU 比值漂移 53-56%"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-25T10:11:15
  kind: evidence
  summary: "跨 CPU 比值漂移 53-56% 不是代码回归：所有传输同向下降（sameloop 0.92→0.62 us，tcp 20.08→5.95）；以新 CPU 重录会让下次 EPYC run 反向失败 116-127%"
  source: "2026-11-25 gh run 45527982445 + 45359431694"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-25T10:39:47
  kind: reversal
  summary: "反转按 CPU 多份 baseline：每 CPU 一份面对开放的 CPU 集合会无限补录；改单一 baseline 的同族比值，新 CPU 只记录不门禁"
  source: "2026-11-25 run 45531290809 EPYC 9V45 触发第三次补录"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-25T10:39:47
  kind: evidence
  summary: "三次 CPU 同族比值稳定：inproc/sameloop 0.989-1.020、ipc/tcp 0.564-0.598、udp/tcp 1.023-1.104；跨族 sameloop/tcp 0.033-0.104。四个负控均被拒"
  source: "2026-11-25 check_baseline.py + runs 45359431694/45527982445/45531290809"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-26T11:40:04
  kind: evidence
  summary: "2026-11-26 本机基线测试：load 12-16 下 TCP 稳定 54us（CI 同族比值 0.566/1.033，本机 0.314/0.399），UDP spread 2.2x 超门禁。v0.1.2 与 HEAD 交错 A/B TCP 50-57us 无差异，判为主机争用而非构帧重构回归；数据不引用、不更 baseline"
  source: "2026-11-26 本地 5x100k + v0.1.2 A/B + CI run 45534917841"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-11-26T12:28:53
  kind: decision
  summary: "所有性能基线统一到 Benchmark 工作流：删 ci.yml 的重复无门禁 performance job；README/benchmark 文档以 CI run 45750463697 为基线表，5800H 本机数字降为历史优化证据"
  source: "2026-11-26 ci.yml + README.md + docs/guide/benchmark.md"
  affects: [grpc-comparison-benchmark]

- time: 2026-11-26T14:41:12
  kind: decision
  summary: "修 tcp_capacity 偶发假红：filler 握手从固定 20000 轮 NOWAIT 改为墙钟预算+事件判据；PEER_BUDGET 2s→10s（仍远小于 60s caller deadline，两类超时不可混淆）"
  source: 2026-11-26 tests/acceptance/tcp_capacity.c
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-26T14:41:12
  kind: evidence
  summary: "tcp_capacity 负控未成立：load 12-16 下 v0.1.3 旧版与修复版都通过，原失败不可复现；只记录结构性风险消除与全量 207/207"
  source: "2026-11-26 tcp-stress old/new 交错 3 轮"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-12-16T13:30:10
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [uv-run-once-benchmark-methodology]
