---
id: gateway-idmap-removed
title: "idmap 删除：库内零消费者且不在 include/ 导出 API"
category: decision
status: active
tags: [gateway, dead-code, api]
created: "2026-12-18T18:31:20"
updated: "2026-12-18T18:31:56"
---

<!-- compiled_truth -->
## 决定

`src/uvrpc_idmap.{c,h}`（gateway msgid 映射）删除，连同 `tests/unit/test_idmap.cpp`、`review_async_regressions` 的 A10、`examples/gateway_demo.c`。规则由维护者给出：**库内零消费者、且不在 `include/` 的导出 API 里，就删；反之保留并记原因。**

## 核实（2026-12-18）

- `grep -rn idmap include/`：无任何引用，所以它不在公共 API 里。
- `grep -rln uvrpc_idmap src/`：只有 `uvrpc_idmap.c` / `uvrpc_idmap.h` 自身，库内零消费者。
- 真实使用者只有它自己的测试和 `gateway_demo` 示例；两者一并删除，否则测试会让死代码看起来是活的（覆盖率 100%）。

## 后果

- `uthash` 现在只剩 server 的 `method → handler` 表一处使用者，`docs/guide/design-philosophy.md` 已同步。
- gateway 场景如果将来要做，需要重新设计：这个模块没有接入任何 RPC 路径，只是带测试的孤立工具。


## Timeline

- time: 2026-12-18T18:31:20
  kind: decision
  summary: "Created this page: idmap 删除：库内零消费者且不在 include/ 导出 API"
  source: "588827e / dev-ghost 决定"
  affects: [gateway-idmap-removed]

- time: 2026-12-18T18:31:56
  kind: decision
  summary: "idmap 模块删除，两条判据都成立"
  source: 588827e
  affects: [gateway-idmap-removed]
