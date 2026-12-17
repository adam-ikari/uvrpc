---
id: a-client-must-be-told-its-connection-died
title: "对端没了必须告诉客户端：is_connected 不能比连接活得久"
category: decision
status: active
tags: [client, transport, uvbus, lifecycle, error-reporting]
created: "2026-10-17T18:22:59"
updated: "2026-12-17T17:12:22"
---

<!-- compiled_truth -->
## Constraint

`uvrpc_client.is_connected` is the gate for the client's three send entry points (`uvrpc_client.c:632/774/845`). **This cached flag must not outlive the connection it describes.** After the server disappears (freed, crashed, restarted, disconnected for any reason), the client must be told, otherwise the next call will: be accepted → actually be written out (**the first** write after the peer's FIN still succeeds, which is exactly why it doesn't look like an error) → then nobody answers → the caller waits until its own deadline, for a server that no longer exists.

This is not a special case of the "capacity limit" but the **normal path for a vanished peer**: any crash, restart or disconnect goes through here. That is how clients discover a dead peer everywhere else (in any other RPC stack).

## One channel, two subscribers

The report **reuses** the internal channel `uvbus_set_conn_close_handler()` (`src/uvbus_internal.h`) that [[server-client-accounting-needs-identity-removal]] built for server-side accounting; no new channel is created. Reason: the notification triggers in `tcp_forget_client()` / `ipc_forget_client()` come **before** their respective `is_server` guards, so they were already safe to call from either side; the in-process disconnect branches are the same. Structurally only two things were missing:

1. **The client side never subscribed** — add `uvbus_set_conn_close_handler(client->uvbus, client_conn_closed, client)` in `uvrpc_client_create`; the callback only clears `is_connected`.
2. **In all four transports the "server left → tell client" half was never reported** — the only direction reported before was the reverse one: "client left → tell server".

## The two halves of the four transports

| Transport | Client left → tell server | Server left → tell client |
|---|---|---|
| TCP / IPC | the EOF branch of `on_client_read` calls `tcp_forget_client` / `ipc_forget_client` (already there) | same `forget_client`: move the **report** out of the `is_server` guard (the guard keeps only teardown) |
| INPROC | reported in the client's own `disconnect` (already there) | in the server disconnect's detach loop, **report first, then detach** (added this round) |
| SAMELOOP | same as above | same as above (added this round; `sameloop_client_t` gains a `client_transport` back-pointer) |
| UDP | connectionless | **none**: there is no close to report, the client can only time out — an inherent property of UDP, not a defect |

INPROC's `inproc_client_t.client_transport` **already existed, was assigned but never read** — it was left for exactly this reverse reachability, and this round finally uses it; SAMELOOP lacked the field and gets it copied from INPROC.

## Ordering and safety

- The report must happen at a moment when **the client can be proven alive**: inside the transport's own read callback / teardown. `uvrpc_client` always outlives its transports — in `client_destroy()`, `uvbus_free()` (which frees the transports) comes before `uvrpc_free(client)` (`uvrpc_client.c:589-616`). So looking up the client through `conn_close_ctx` from the read callback is safe.
- For the two socket transports, **only** the **report** moves out of the guard. Teardown (`parent_transport = NULL` + `uv_close()`) still happens only on the server side: that block belongs to `uvrpc_client`, and calling `uv_close()` here would mean handing a pointer into memory that has already been returned.

## Deliberately not done

- **Do not tear down the client in the callback**: the block belongs to `uvrpc_client`, which closes and frees it itself.
- **Do not touch `bus->is_active`**: the three entry points read `is_connected`; fix only the wrong fact.
- **`inproc_send()` silently returning `UVBUS_OK` when there is no endpoint** is a separate defect (something is sent to nobody yet success is reported). Once the notification is in place it is unreachable through the public API, so it is not fixed this round; fixing it would need a uvbus-level test.

## Evidence (2026-10-17, commit b1e0ca9)

Gate `tests/acceptance/client_sees_close.c` (→ `client_sees_close` + `client_sees_close_memcheck`), **four rows**: TCP / IPC / INPROC / SAMELOOP. After the server is `free`d, the next call must return `UVRPC_ERROR_NOT_CONNECTED` **immediately**, not be accepted and left to time out. Before the fix all four rows were red ("accepted and left to time out").

Regression matrix (each half is load-bearing, neither is optional): revert only the client registration → all four rows red; revert only the transport-side report → all four rows red; restore → all green. Verification: 195/195 ctest, ASan 188/188, UBSan 188/188, valgrind on the new gate 0 errors / 0 definitely lost.

## Leftovers

- **UDP has no close to report** (inherent, not a defect).
- **The TCP capacity-limit half is only visible to callers through this notification**: the transport-side accept-and-close only produces a FIN; with no subscriber it is as if it never happened. See the "two numbers" section of [[server-client-accounting-needs-identity-removal]] and commit d200429.


## Timeline

- time: 2026-10-17T18:22:59
  kind: decision
  summary: "Created this page: 对端没了必须告诉客户端：is_connected 不能比连接活得久"
  source: "2026-10-17 修 b1e0ca9 时确立：一条通知通道、两个订阅者，四条传输都要走"
  affects: [a-client-must-be-told-its-connection-died]

- time: 2026-10-17T18:22:59
  kind: decision
  summary: "uvrpc_client 缓存的 is_connected 是三个发送入口的闸门，不能比连接活得久。服务端消失（free/崩溃/重启/断线）后客户端必须被告知，否则下一次调用被接受、写出去（对端 FIN 后首写会成功）、无人应答，调用方等满整个 deadline。上报复用服务端记账那条内部通道，四条传输都要覆盖。"
  source: "2026-10-17 commit b1e0ca9 + tests/acceptance/client_sees_close.c"
  affects: [a-client-must-be-told-its-connection-died]

- time: 2026-10-28T14:05:26
  kind: note
  summary: "本轮修复自身带出一个缺陷：b1e0ca9 加了 uvbus_set_conn_close_handler() 调用却没有包含 src/uvbus_internal.h，于是那是个隐式声明。GCC 11 只警告、22.04 job 照过，GCC 15 升级为错误才暴露 —— 说明「本机 195/195 绿」证明不了可移植性，只有 origin 上的 CI 能。已补 include（1976080）。"
  source: "2026-10-28 gh run 40640382388 日志（uvrpc_client.c:462）"
  affects: [a-client-must-be-told-its-connection-died]

- time: 2026-12-16T12:40:37
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [a-client-must-be-told-its-connection-died]

- time: 2026-12-17T17:12:22
  kind: note
  summary: "本轮修掉了「Deliberately not done」里留的 uvbus 层缺陷：对端消失后 transport->is_connected 仍为 1，uvbus_is_connected() 说已连接，uvbus_send() 在 INPROC/SAMELOOP 丢弃帧、在 TCP/IPC 写半关闭连接，却都返回 UVBUS_OK。INPROC/SAMELOOP 在服务端 detach 循环里清客户端 transport 的标志；TCP/IPC 在客户端读到 EOF 时清。新增 UVBUSTest.SendAfterPeerGoneDoesNotReportSuccess（四种传输，UDP 因无连接例外），四条变异各自变红。"
  source: "tests/unit/test_uvbus.cpp + tests/mutations/default.txt（4 条 peer-gone 变异）"
  affects: [a-client-must-be-told-its-connection-died]
