---
id: test-port-probe-is-not-a-reservation
title: "测试探测到的端口不是预留：绑定前再探测，失败就换一个"
category: concept
status: active
tags: [testing, flaky, ports, parallel]
created: "2026-12-19T16:04:49"
updated: "2026-12-19T16:07:32"
---

<!-- compiled_truth -->
## Constraint

`acceptance_free_port()` 只是**当时**的一个提示，不是预留。它 bind 一个探针 socket、问内核拿到端口号、然后关掉；从关闭到真正 bind 之间的窗口里，任何并行测试都可以拿走同一个端口。

## Why it bites

- 272 个 ctest 并行跑，每个进程都在 bind(0)，内核在几乎同一时刻会把同一个候选交给两个进程。
- TCP 与 UDP 的端口空间是分开的：探测 TCP 只证明 TCP 当时空闲。
- 复用探测结果的时间越长，窗口越大。`span_invariance`、`transport_payload_alignment`、`await_span`、`teardown_orders` 都会把同一个端口跨多个传输用例反复绑定；Debug/ASan 更慢，窗口更大。
- 实测：`transport_payload_alignment` 的 UDP bind 报 `address already in use`；`span_invariance` 在 10 轮并行循环里失败两次（ASan 下也失败过一次）。

## Rule

1. 需要端口时**紧挨着 bind 之前**探测，不要在一开始探测、几秒后再用。
2. bind 失败就释放并**换一个新端口重试**（`acceptance_free_port_retry()` 就是为此写的；测试里的 server 创建循环直接重试 `uvrpc_server_start`）。
3. 一个用例一个端口，不要在一个用例失败后继续复用它的地址。
4. 端口竞争造成的失败是**环境失败**，不是被测代码的缺陷：看到 `EADDRINUSE` 先查这里，不要先改协议逻辑。

## Evidence

- 修复后连续 10 轮全量并行 ctest 通过；修复前两个 10 轮循环各失败一次。
- 不能证明“永不失败”：剩余窗口仍然存在，只能靠重试收敛。


## Timeline

- time: 2026-12-19T16:04:49
  kind: decision
  summary: "Created this page: 测试探测到的端口不是预留：绑定前再探测，失败就换一个"
  source: "2026-12-19 span_invariance / transport_payload_alignment 并行失败"
  affects: [test-port-probe-is-not-a-reservation]

- time: 2026-12-19T16:07:32
  kind: decision
  summary: "记录端口竞争规则"
  source: commits 065f654 b8ddd0d 02ba582
  affects: [test-port-probe-is-not-a-reservation]

- time: 2026-12-19T16:07:32
  kind: evidence
  summary: "span_invariance/transport_payload_alignment 并行 UDP EADDRINUSE；四 个多用例测试改为绑定前探测 + start 失败换端口重试；10 轮通过"
  source: commits 065f654 b8ddd0d 02ba582
  affects: [test-port-probe-is-not-a-reservation]
