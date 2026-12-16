---
id: grpc-comparison-benchmark
title: "与 gRPC 的性能对比口径：同机同法测默认调用路径，不宣称谁更快"
category: decision
status: active
tags: [benchmark, grpc, methodology]
created: "2026-11-24T14:10:50"
updated: "2026-12-16T12:56:43"
---

<!-- compiled_truth -->
The conclusions and methodology on this page were fixed with the v0.1.1 release on 2026-11-25: tag `v0.1.1` points at `1b98fd0`, and the asset `uvrpc-0.1.1-linux-x86_64.tar.gz` has sha256 `90f9c44357d2814c368ea9381f3de1eebe0e40d06a9af2b403241b063920e12f`. How it was built: `./build.sh clean && ./build.sh release mimalloc`; 207/207 ctest; after extracting the tarball, both static and shared linking smoke tests passed, and the downloaded file's sha256 matched the local one. The shared library SONAME is still `libuvrpc.so.0`, the ABI is compatible with v0.1.0, only the versioned file name became `libuvrpc.so.0.1.1` (CMakeLists `VERSION 0.1.1` and `SOVERSION 0`). The README badge now points at v0.1.1 as well.


## Timeline

- time: 2026-11-24T14:10:50
  kind: decision
  summary: "Created this page: 与 gRPC 的性能对比口径：同机同法测默认调用路径，不宣称谁更快"
  source: "2026-11-24 benchmark/grpc_ping_pong.cc + compare_grpc.sh 实测"
  affects: [grpc-comparison-benchmark]

- time: 2026-11-24T14:10:50
  kind: decision
  summary: "记录 gRPC 对比的口径、构建开关与本机实测结论"
  source: "2026-11-24 docs/guide/benchmark.md + 两次本机会话"
  affects: [grpc-comparison-benchmark]

- time: 2026-11-24T14:10:50
  kind: evidence
  summary: "两次本机会话：UVRPC tcp 74.64/71.99 us vs gRPC 64.72/70.47 us，差距从 13% 缩到 2% 且第二次区间重叠；判为同量级无稳定顺序"
  source: "2026-11-24 ./benchmark/compare_grpc.sh 100000 5 × 2"
  affects: [uv-run-once-benchmark-methodology]

- time: 2026-11-24T14:45:48
  kind: decision
  summary: "反转'同量级无稳定顺序'结论：sweep 索引修复后 UVRPC TCP 比 gRPC 快 2.57x、RSS 低 3.6x"
  source: "2026-11-24 docs/guide/benchmark.md + interleaved A/B"
  affects: [grpc-comparison-benchmark]

- time: 2026-11-24T14:45:48
  kind: reversal
  summary: "反转'与 gRPC 同量级无稳定顺序'：sweep 索引修复后交错实测 UVRPC 27.98 us vs gRPC 72.04 us，RSS 3.6x 更低"
  source: "2026-11-24 callgrind + interleaved A/B + compare_grpc.sh"
  affects: [deadline-sweep-index, uv-run-once-benchmark-methodology]

- time: 2026-11-24T15:16:40
  kind: decision
  summary: "修正 RSS 为 4.4x 并补上 CI 门禁口径"
  source: "2026-11-24 benchmark.yml + pending-ring-size-balance"
  affects: [grpc-comparison-benchmark]

- time: 2026-11-24T15:46:23
  kind: decision
  summary: "新增用 gRPC 同步调用方式测 UVRPC 的第三条对比路径与 2.89x 结果"
  source: "2026-11-24 benchmark/uvrpc_sync_ping_pong.cc + 5x100k 干净会话"
  affects: [grpc-comparison-benchmark]

- time: 2026-11-25T14:27:53
  kind: decision
  summary: "补记 v0.1.1 发布：资产、sha256 与验证方式"
  source: 2026-11-25 release v0.1.1
  affects: [grpc-comparison-benchmark]

- time: 2026-11-25T14:27:53
  kind: decision
  summary: "新建 v0.1.1 release（保留 v0.1.0 历史）；版本号同步 CMakeLists 与 README 徽章，资产布局不变、SONAME 不变"
  source: 2026-11-25 gh release create v0.1.1
  affects: [grpc-comparison-benchmark]

- time: 2026-11-25T21:13:02
  kind: decision
  summary: "v0.1.2 发布：tag bc9a20d，sha256 da304e25…；含诊断语义、full archive 链接门禁与注释修正"
  source: "2026-11-25 gh release v0.1.2 + 207/207 ctest"
  affects: [grpc-comparison-benchmark]

- time: 2026-11-26T13:09:52
  kind: reversal
  summary: "反转'gRPC 对比门禁'：改为信息性数据，删掉 Check gRPC comparison gates 步骤；外部库数字随硬件/版本/负载漂移，不该决定本项目 CI 成败"
  source: "2026-11-26 benchmark.yml + CI run 45758849311"
  affects: [pending-ring-size-balance]

- time: 2026-11-26T13:54:12
  kind: decision
  summary: "v0.1.3 发布：tag f68e47b，sha256 e16709ed…；含 handler 大小写查重、共享构帧、CI-only 基线与 gRPC 信息性对比"
  source: "2026-11-26 gh release v0.1.3 + 207/207 ctest"
  affects: [grpc-comparison-benchmark]

- time: 2026-12-16T12:56:43
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [grpc-comparison-benchmark]
