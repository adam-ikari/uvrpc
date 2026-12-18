---
id: server-client-accounting-needs-identity-removal
title: "服务端连接台账必须能按身份删除，否则泄漏会变成策略旁路"
category: decision
status: active
tags: [server, transport, uvbus, api-design, resource-accounting]
created: "2026-10-12T05:58:25"
updated: "2026-12-18T13:58:20"
---

<!-- compiled_truth -->
## Constraint

The server keeps one record per accepted connection (`uvrpc_server.client_ctxs[]` + `current_clients`), and **the removal path must exist alongside the insertion path**. A ledger that only grows hurts in two ways, and the second is far worse than the first:

1. **Leak**: the block a record points to is never freed (the TCP block is 256KB, with the read buffer inside it).
2. **Policy bypass**: the `max_clients` gate (`uvrpc_server.c:78`) compares exactly this number. `current_clients` then degrades from "a count" to "the historical high-water mark": with `max_clients = N` the server effectively serves only **the first N clients that ever connected**, returning `UVRPC_ERROR_MAX_CLIENTS` afterwards even when no connection is open at that moment.

Layer 2 has a subtler variant: the ledger is scanned by **pointer** (the `is_new_client` check in `server_recv_callback`), and once a block is freed, `malloc` may hand the same address to a new connection's record — so the scan **matches the new entry**, the request is let through, and the gate is silently bypassed. No error, no crash; the gate just works intermittently.

## Root cause: the notification cannot carry identity

`uvbus_close_callback_t` is `void (*)(void*)`: a bare `void*` cannot say "**which** connection left". Yet the server accounts by identity — `client_ctxs[]` stores exactly that pointer. So this public typedef is **structurally incapable** of carrying what removal needs; it is not that the caller did not want to wire it up.

**Conclusion: when an existing callback's signature cannot hold what the layer above needs, add an internal channel; do not change the public signature.** This repository's answer is `uvbus_set_conn_close_handler()` in `src/uvbus_internal.h`, with two private fields on `struct uvbus_transport` (`conn_close_cb` / `conn_close_ctx`, placed next to the existing anchor `callback_ctx`). The public header only gains additions, and `uvbus_close_callback_t` stays as it is — it is still referenced by `tests/uvbus_test.c:219` and `docs/architecture/index.md`.

**This channel has two subscribers.** This page covers "the client left → tell the server"; the opposite direction, "the server left → tell the client", rides the same channel, see [[a-client-must-be-told-its-connection-died]]. At the time only the channel and one direction were built; the other half was added on 2026-10-17 (commit b1e0ca9).

## Report points: sockets report from the read callback, in-process from disconnect

**The report must happen at the moment the owner is proven alive.** The four transports split into two groups, each with such a moment:

- **TCP / IPC**: call `tcp_forget_client()` / `ipc_forget_client()` in the EOF branch of `on_client_read`, **not** from `on_client_close`. The reasoning has the same source as [[embedded-handle-must-outlive-close]] but runs the other direction: `on_client_read` is the only moment that proves the transport is still alive, because it holds `transport` (via `stream->data`). By the time the close callback actually runs, `tcp_free` / `ipc_free` may already have freed the transport, and looking up the server backwards through `parent_transport` would then be a UAF.
- **INPROC / SAMELOOP**: no socket and no EOF; the client leaves via its own `disconnect`. Both transports **already** called `inproc_remove_client()` / compacted the SAMELOOP table, so their own accounting was correct — only the report step was missing. The report point is just before the table removal, reaching the server transport through `endpoint->server_transport` / `server->server_transport`.

Both groups' reachability argument is the same, and both rest on an **already existing guard condition**: `client->server_endpoint` / `client->server` is non-NULL if and only if the server entry is still alive, because the server's own disconnect clears every client's back-pointer before freeing. SAMELOOP lacked that back-pointer; `sameloop_server_t` gained a `server_transport` field (assigned in `sameloop_listen`). INPROC's `inproc_endpoint_t.server_transport` already existed.

The order is always: **notify first (`conn_close_cb`), then compact the table, then free / `uv_close()`**. Doing it the other way hands the callback a pointer that has already vanished from the table, with no entry left to remove.

## Two required guards

- **`transport->is_server`**: `on_client_read` also serves the client's own outgoing connection (TCP `uvbus_transport_tcp.c:451`, IPC `on_client_read`). On the client side that block belongs to `uvrpc_client` and is closed and freed by it; `uv_close()` here would pass a pointer ahead of memory already handed back. Both TCP and IPC need this check. The in-process pair cannot trigger it (the client branch of `disconnect` takes another route).

  Correction of 2026-10-17: this guard **should cover only teardown, not the report**. The notification in `tcp_forget_client()` / `ipc_forget_client()` fires **before** the respective guards and was always safe to call from either side; the client side was previously gated as a whole, so the "server left" half was never reported. The fix is to **move the report out of the guard** (teardown stays inside), not to duplicate the report outside it.
- **Compact rather than leave holes**: the broadcast / shutdown loops over `clients[]` index directly, and TCP's plain broadcast path dereferences `clients[i]` with **no guard at all**. A hole means the next broadcast steps into it. Same for `client_ctxs[]`, whose `is_new_client` scan reads a hole as "an unfamiliar pointer", making a reconnecting old client look like a new one.

## Two numbers: the transport's connection limit ≠ max_clients

`current_clients` on this page **counts only clients that have spoken**: the `is_new_client` scan creates an entry only when **a request is read**, so a connection that never sends a byte is not counted.

Each transport has **another** connection limit, independent and fixed, which `uvrpc_config_set_max_clients()` cannot change:

| Transport | Connection limit | Behaviour at the limit |
|---|---|---|
| TCP | `UVBUS_MAX_CLIENTS` = 1024 | A new connection is **closed immediately after accept** (FIN to the peer), see d200429 |
| UDP | 1024 (hardcoded) | Idle peers expire and their slots are reused; new peers are refused only while all are active |
| SAMELOOP | `SAMELOOP_MAX_CLIENTS` = 64 | `connect` fails synchronously |
| IPC / INPROC | none (table doubles on demand) | — |

So **the two numbers diverge**: a thousand connections can sit on TCP while `uvrpc_server_get_client_count()` reports 0. Both consequences are easy to trip over:

1. **`max_clients` cannot stand in for the transport limit.** Lowering it does not make the transport accept fewer connections (a connection is not a client until a request is read), and raising it does not make the transport accept more (1024 is 1024). The two gates are at different levels, and neither constrains the other.
2. **A transport-level refusal must give the peer a signal**, otherwise the connection sits in the accept queue "connected to nothing", and the `max_clients` layer never gets a turn. For an RPC client that signal also needs a receiver — see [[a-client-must-be-told-its-connection-died]].

Already landed in `include/uvrpc.h`: the docs for the `max_clients` field and `uvrpc_config_set_max_clients()` state the two-level relationship and each transport limit, and the wording of `uvrpc_server_get_client_count()` was corrected along the way (it counts "clients that have spoken", not sockets).

The UDP half was added on 2026-11-23: idle expiry in `uvbus_transport_udp.c` calls `conn_close_cb(&client_addrs[i], ...)` before marking the slot idle, so `server_conn_closed()` from [[server-client-accounting-needs-identity-removal]] removes the upper-layer entry by identity; the slot itself is not compacted because `client_ctx` is its address. The gate `tests/acceptance/udp_peer_expiry.c` uses `max_clients=1` to expire a silent client and then lets a second client reuse the slot: before the fix the second was refused, after the fix the count drops to zero and returns to 1.

## Evidence (2026-10-12)

Gate `tests/acceptance/client_churn.c` (→ `client_churn` + `client_churn_memcheck`): **3 rounds each on the four transports** of connect/call/disconnect with `max_clients = 1`. **The first round passes whether or not it is fixed** — that is the point: it only turns red after "a client came and left".

Regression matrix (each piece carries weight independently; removing one turns only the matching transport red, 6 FAILs each):
- Remove server registration (`uvbus_set_conn_close_handler`) → all four red.
- Remove the socket-side report (`if (transport->conn_close_cb)` → `if (0)`, keeping close and free) → TCP + IPC red.
- Remove the in-process report → only INPROC + SAMELOOP red, TCP/IPC still green.

Verified: 186/186 ctest (184 + `client_churn` + `client_churn_memcheck`), ASan 182/182, UBSan 182/182, valgrind on `client_churn` (all four transports pass) / `client_teardown` / `listen_failure` all 0. ASan and UBSan are **green both before and after** the fix — this class of defect (wrong counting semantics) is unrelated to memory safety, and only targeted assertion tests can catch it.

The transport-layer half has its own gate: `tests/acceptance/tcp_capacity.c` (→ `tcp_capacity` + `tcp_capacity_memcheck`). It fills the TCP table with `UVBUS_MAX_CLIENTS` **raw connections that connect but never speak** — visible to the transport, completely invisible to the RPC layer, exactly the "two numbers diverge" situation — then kills one raw TCP peer and one uvrpc client, requiring both to be told. Before the fix both checks were red, taking 5.1s (both budgets burned); after, 2.6s.

## Open items

- **The transport connection limit and `max_clients` are neither merged nor clamped.** Merging the 5 per-transport limits into one shared internal constant and clamping in `uvrpc_server_create` as `max_clients = min(requested, limit)` was considered. **Documentation only, no code**: clamping changes the other gate (see "Two numbers" above), neither replaces the transport's accept-and-close nor expresses the different "at the limit" behaviours of UDP and SAMELOOP.
- The one-item leftover of `uvrpc_server_stop()` flipping only a flag was resolved on 2026-10-17: stop closes session admission, not the listener, see [[server-stop-is-admission-not-unbind]]. Note that the earlier sentence "does not actively disconnect any connections" had the direction backwards — the contract requires existing connections to **complete normally**; what is missing is "does not accept new connections".


## Timeline

- time: 2026-10-12T05:58:25
  kind: decision
  summary: "Created this page: 服务端连接台账必须能按身份删除，否则泄漏会变成策略旁路"
  source: created via brain create-page
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-10-12T05:59:55
  kind: decision
  summary: "服务端 client 台账只增不减：泄漏是表象，真正伤害是 max_clients 闸门骑在同一个数字上，于是缓慢把服务端锁死。"
  source: "commit 1ce8a11 + tests/acceptance/client_churn.c"
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-10-12T06:17:30
  kind: decision
  summary: "服务端 client 台账只增不减：泄漏是表象，真正伤害是 max_clients 闸门骑在同一个数字上，于是缓慢把服务端锁死。四条传输全部需要上报，socket 与 in-process 走的是两条不同的路。"
  source: "commits 1ce8a11 + 22ed29d + tests/acceptance/client_churn.c"
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-10-12T06:17:30
  kind: decision
  summary: "22ed29d 把 in-process 两条接上：SAMELOOP 补 server_transport 反向指针，INPROC 复用已有的 server_transport；上报点在各自 disconnect 的删表之前。churn 门禁从 2 条扩到 4 条传输，拆掉 in-process 上报只让 INPROC/SAMELOOP 变红。"
  source: commit 22ed29d
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-10-15T03:50:09
  kind: note
  summary: "max_clients 有两套天花板，且配置那一套是开口的（未修缺口）：uvrpc_config_set_max_clients(N) 没有上界钳制（uvrpc_server.c:295 只把 0 归成 1024），而传输层的上限是编译期常量、五条各不相同——TCP 1024（UVBUS_MAX_CLIENTS）、UDP 1024（udp.c:442 硬编码）、SAMELOOP 64、IPC 与 INPROC 无上限（表自动扩容，配 5000 真的能用）。uvbus_listen(bus) 不带参数，没有通道把配置传下去。于是配到 1024 以上时 TCP/UDP 超售：TCP 的 on_server_connection 在 :332 触发 error_cb 后直接 return 而不 uv_accept，内核层面握手已完成，客户端的 connect_cb 报 OK，请求却永远没人读——静默挂死；UDP 则因 peer 表满而交 NULL 身份，server_recv_callback 会把 NULL 记进 client_ctxs[]，此后所有满表 peer 被并成同一个客户端（同一类身份塌陷，只是走的是 NULL 路径而非悬垂指针路径）。因此不能一刀切把配置钳到 1024——那会让今天确实能用的 IPC/INPROC 倒退；正确修法要按传输取天花板，属于设计变更，与本页已修的台账删除缺陷分开记。"
  source: "connect_refund 与 5 驱动 vtable 对照审计（2026-10-15）"
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-10-17T17:17:48
  kind: decision
  summary: "stop 的遗留清空：准入层已生效，指向新页 server-stop-is-admission-not-unbind"
  source: commit 73fd203
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-10-17T18:23:39
  kind: decision
  summary: "补上「两个数字」一节：current_clients 只数说过话的客户端，每个传输另有一层固定连接上限，两者是不同层次的门，max_clients 既改不动也替代不了传输层。遗留改为显式记下「不合并/不夹紧」的决定。"
  source: "2026-10-17 commit d200429 + tests/acceptance/tcp_capacity.c"
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-10-17T18:23:39
  kind: evidence
  summary: "两个订阅者：客户端侧的「服务端走了→告诉客户端」是同一通道的另一半（b1e0ca9）。TCP 传输层 1024 上限到顶改为 accept-and-close（d200429），门禁 tcp_capacity 用 1024 条只连不说话的连接演示两个数字分开。结论：max_clients 与传输上限不合并、不夹紧，只写文档。"
  source: "commit b1e0ca9 + d200429, tests/acceptance/client_sees_close.c + tcp_capacity.c"
  affects: [a-client-must-be-told-its-connection-died, one-dist-dir-many-configs]

- time: 2026-10-17T18:25:11
  kind: note
  summary: "UDP 的同类隐患，换个外形：UDP 的 client 身份是 server->client_addrs[] 里的一个稳定槽位地址。若给 UDP 加空闲槽回收/LRU（\"满了就顶掉最久不说话的\"），新 peer 会继承那个槽位地址，而 is_new_client 的指针扫描会把它读成同一个客户端——不是漏掉一个客户端，而是把两个不同 peer 认成一个，回复发错人。所以 UDP 加回收前必须先给身份加上\"这一代\"的区分（或换非地址身份）。本轮只记录，不实现。"
  source: "2026-10-17 讨论：UDP 无连接，槽位复用会伪造身份"
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-11-23T22:42:36
  kind: decision
  summary: UDP identity removal now goes through conn_close_cb when an idle peer slot expires
  source: "2026-11-23 src/uvbus_transport_udp.c + tests/acceptance/udp_peer_expiry.c"
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-11-23T22:42:36
  kind: evidence
  summary: "UDP now reports idle peer expiry through conn_close_cb before reusing the stable client_ctx slot; no array compaction"
  source: "2026-11-23 src/uvbus_transport_udp.c, tests/acceptance/udp_peer_expiry.c"
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-12-16T13:25:59
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [server-client-accounting-needs-identity-removal]

- time: 2026-12-18T13:58:20
  kind: decision
  summary: "UDP 满表时交给上层的 NULL 不再是身份：server_recv_callback 直接丢弃无法识别来源的请求。NULL 无法比较、存储或删除（server_conn_closed 对 NULL 直接返回），存进 client_ctxs[] 会永久占掉一个 max_clients 名额。门禁 udp_full_table：1024 个只发注册包的 peer 占满传输表后，旧代码 count=1 且第二个真实客户端被拒，修复后 count=0 且两个都得到应答。"
  source: "8e0341b + tests/acceptance/udp_full_table.c"
  affects: [server-client-accounting-needs-identity-removal]
