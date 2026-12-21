---
id: uvhttp-consumer-integration
title: "uvhttp 作为 uvrpc 消费者的集成结果"
category: reference
status: active
tags: [integration, uvhttp, consumer, packaging]
created: "2026-12-22T01:01:09"
updated: "2026-12-22T01:01:09"
---

<!-- compiled_truth -->
## 结论

`uvhttp`（HTTP 层）可以直接消费 `uvrpc`（RPC 层）：一个进程、一个 `uv_loop_t`，
HTTP 路由的 handler 里用 uvrpc 的阻塞式 async 块做一次 RPC 往返，再同步写回 HTTP 响应。
实测 `rpc ok: hello from http`，`uv_loop_close == 0`。

## 两个项目的 libuv 版本不同

- uvhttp 针对 **libuv 1.52.1** 编译
- uvrpc 内嵌 **libuv 1.47.0**（`deps/libuv`）

链接时 uvhttp.a 的 `uv_*` 未定义符号由 `libuvrpc_full.a` 里的 1.47 满足。
本次场景（HTTP 监听 + INPROC RPC + 关闭）没有暴露 ABI 问题，但这不等于版本差异安全：
`uv_loop_t` 等结构布局由 1.47 的头决定，uvhttp 的代码是按 1.52 头编译的。

## 链接配方（2026-12-22 实测）

头文件：

- `uvhttp/include`、`uvhttp/deps`（miniz）、`uvhttp/deps/llhttp/include`、
  `uvhttp/deps/mbedtls/include`、`uvhttp/deps/uthash/src`
- `uvrpc/include`、`uvrpc/deps/libuv/include`

对象/归档（顺序重要，uvhttp 在前）：

1. 消费者源码 + `uvhttp/deps/miniz*.c`（miniz 没有归档）
2. `uvhttp/build/dist/lib/libuvhttp.a`
3. `uvhttp/deps/llhttp/build/libllhttp.a`
4. `uvhttp/deps/mbedtls/build/library/libmbedtls.a`、`libmbedx509.a`、`libmbedcrypto.a`
5. `uvhttp/deps/xxhash/libxxhash.a`
6. `uvrpc/dist/lib/libuvrpc_full.a`
7. `-lpthread -lm -lrt -ldl`

## 过程中修的是消费者自己的问题

第一次跑 `uv_loop_close` 返回 `-16`：消费者忘记 `uv_close` 那个停止用的 timer。
补上后为 0。库本身没有暴露缺陷。


## Timeline

- time: 2026-12-22T01:01:09
  kind: decision
  summary: "Created this page: uvhttp 作为 uvrpc 消费者的集成结果"
  source: "2026-12-22 实测"
  affects: [uvhttp-consumer-integration]

- time: 2026-12-22T01:01:09
  kind: decision
  summary: "uvhttp.a 与 libuvrpc_full.a 可以同进程共存：uvhttp 针对 libuv 1.52 编译，运行时用 uvrpc 内嵌的 1.47，实测 HTTP→RPC→HTTP 正常且 loop 干净关闭"
  source: 2026-12-22
  affects: [uvhttp-consumer-integration]
