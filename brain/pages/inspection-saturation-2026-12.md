---
id: inspection-saturation-2026-12
title: "2026-12 巡检饱和：已验证的清扫与下一步需要的方向"
category: reference
status: active
tags: [inspection, coverage, fuzz, valgrind, benchmark, mutation]
created: "2026-12-20T06:52:44"
updated: "2026-12-20T06:53:02"
---

<!-- compiled_truth -->
## 结论

到 2026-12-20，常规巡检（找代码缺陷）已无新发现。下面的清扫都做过，不必重跑；下一步需要维护者给方向：继续硬化、功能、发布还是文档。

## 已做过的清扫与结果

| 清扫 | 配置 | 结果 |
|---|---|---|
| 全量 ctest | build（Release, mimalloc） | 293/293 |
| ASan | build-asan, detect_leaks=1 | 281/281 |
| UBSan | build-ubsan, -fno-sanitize-recover=all | 279/279 |
| TLS 构建 | build-tls | 295/295 |
| 行覆盖率 | build-cov (--coverage) | src/ 84.2%；非 TLS 函数全部进入过 |
| 帧解码器 fuzz | -fsanitize=fuzzer,address,undefined | 约 86M 次执行；代码边覆盖停在 102；无崩溃 |
| valgrind 补扫 | 15 个没有 memcheck 变体的 acceptance 二进制 | 全部 exit 0，无 definite leak |
| 性能比例门 | benchmark/check_baseline.py | OK（最差 ipc/tcp 30.5% 偏差，容差 50%） |
| 变异门禁 | tests/mutations/default.txt | 49/49 变红，0 survived |

## 已知限制或差异（不是缺陷）

- UDP 读缓冲溢出后 reset 属设计差异：无连接，下一个数据报从帧边界重新对齐。
- 超长帧 reset 是 tests/acceptance/payload_bounds.c 已文档化的 hard wall。
- TLS 只有 tls_roundtrip 一个用例覆盖，且按 [[tls-auth-deferred]] 属 defer 范围。
- 多配置共用 dist/：切换 build 目录前必须清 dist/lib/libuvrpc.a（见 [[one-dist-dir-many-configs]]）。
- 并行全量构建偶发 0 字节产物：先看构建 rc，必要时 -j4。

## 下一步

没有方向时继续巡检的边际收益很低。候选方向：功能（如可配置帧上限）、发布工程、文档、或传输层分帧的专门 fuzz harness（最近缺陷集中处）。


## Timeline

- time: 2026-12-20T06:52:44
  kind: decision
  summary: "Created this page: 2026-12 巡检饱和：已验证的清扫与下一步需要的方向"
  source: "2026-12-20 巡检会话"
  affects: [inspection-saturation-2026-12]

- time: 2026-12-20T06:53:02
  kind: decision
  summary: "记录已完成的巡检清扫与结果，避免重复；下一步需要方向裁决"
  source: "2026-12-20 巡检会话"
  affects: [inspection-saturation-2026-12]
