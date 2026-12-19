---
id: sibling-transports-must-be-diffed
title: "5 个平级传输会各自落后：修一处就去 diff 其余四处"
category: decision
status: active
tags: [transport, uvbus, maintenance, review-process]
created: "2026-10-12T07:25:21"
updated: "2026-12-20T04:18:23"
---

<!-- compiled_truth -->
## Constraint

[[uvbus-transport-abstraction]] says the 5 transports (tcp / udp / ipc / inproc / sameloop) implement the same vtable contract as peers and must behave identically. But **nothing enforces that they do** — no shared common implementation, no compile-time constraint, no cross-transport comparison test. So the recurring defect shape in this repository is not "the code was wrong" but **"it was fixed correctly in only one transport"**.

## The six times it has happened (2026-10-11 ~ 10-12)

1. **The `ebf1ea2` omission**: all three accepted-client error paths in TCP (`uv_read_start` / realloc / `uv_accept` failure → close and reclaim) were fixed, but IPC mirrored only the last two. **IPC never got the `uv_read_start` failure path**, so a peer that can never be read stayed in the server's `clients[]`, counted and unreachable, until `6160c5c` added it.
2. **`1ce8a11` vs `22ed29d`**: the "disconnect not reported" bug was fixed first for the two socket transports (TCP / IPC), while the two in-process ones (INPROC / SAMELOOP) were **explicitly excluded in a test comment**. Same counter, same `max_clients` gate; the in-process pair lock the server up just the same. It had to be revisited within a fortnight.
3. **Client-side `uv_read_start`**: TCP has an `if (client)` null check; IPC dereferences `&client->pipe_handle` directly. Same function shape, one guarded, one not.
4. **Error return values**: `udp_broadcast()` and `udp_send_to()` check and reclaim on `uv_write` / `uv_udp_send` returns; TCP / IPC broadcast loops and UDP's registration packet did **not** (`d8d749c`).
5. **`send_to` target validation** (`35694e3`): `uvbus_send_to()` passes the client argument **through as-is**, so "is the target usable" belongs to each `send_to` slot. Four did it; **SAMELOOP checked nothing**, going straight to `__builtin_prefetch(&client->recv_cb)` and calling, so a null target was a NULL dereference and a segfault. The gate output printed OK for four and exit 139 for the fifth.
6. **Payload validation** (`306ce80`, the best illustration of "which layer should fix it"): `uvbus_send/send_to/broadcast` pass the payload through, and in TCP / UDP the frame construction's `memcpy(size bytes)` **happens before checking whether there is a peer**. With no peer both returned `UVBUS_OK` early (saying all is well without looking at the payload); with a peer it read from an address that does not exist. IPC / INPROC / SAMELOOP already rejected an empty payload.

## Where to fix: whose invariant is it

Cases 5 and 6 look isomorphic but **the fixes are opposite**, and the difference is whose invariant it is:

- **Transport-specific invariant → add it to every driver.** "Target usable" is one: `target` is a client handle on four transports and a `sockaddr` on UDP, with different meaning and different criteria (INPROC also has an `is_active` layer), so each must check for itself.
- **Cross-transport invariant → fix once at the entry layer.** "The payload is readable bytes" means exactly the same on all five (byte count + length), so **one line each at the three entry points in `uvbus.c`** using `uvbus_payload_is_usable()`, rather than once per driver × 3 slots.

The benefit is more than saved code: **a new transport automatically inherits the entry-layer guards**, whereas per-transport guards get missed again with each new transport — exactly how cases 1, 3 and 5 slipped.

**Keep the existing per-transport guards**; do not delete them: a vtable slot is in principle reachable without going through the bus layer, so the entry-layer guard is the primary defense and the transport-layer guard is defense in depth. The regression matrix confirmed that ordering: removing only the entry-layer guard → `payload_guard` segfaults on the first transport; removing only TCP's transport-layer guard → still all green.

## How: diff is an audit tool, not just an editing tool

After getting a fix on one transport, compare those lines section by section against the corresponding functions in the other four drivers instead of judging from memory that "they should all be about the same". Five of the six cases above were **only visible in a side-by-side diff**; by impression, all would have been missed.

Three signals, any of which means it is worth stopping to compare:

- A guard like `if (client)` in one transport's function but not elsewhere.
- One driver checks a `uv_*` return, another discards it.
- A fix comment mentions only one transport's name.

**It also works in reverse**: when you see what looks like "redundant" defensive code in one driver, first ask whether the other four have it too — it is often the shape left by a pit someone already fell into.

## When they may differ

**Not every difference is a defect**; keep the ones where the semantics genuinely differ:

- sameloop's `SAMELOOP_MAX_CLIENTS 64` is a fixed array (zero heap allocation is its design goal).
- **Only TCP / IPC have refcounting.** UDP / INPROC / SAMLOOP's `*_free` call `uvrpc_free(transport)` directly, which looks like an omission but is not: TCP / IPC connects are asynchronous and the last reference must be dropped by `on_client_connect`; the other three connect synchronously, so no callback outlives the connect call. **This one is an example of a difference audited and confirmed to be design.**
- UDP has no connection lifecycle and therefore **no "left" signal**; `client_addrs` only growing is an inherent limitation of a connectionless transport (see [[callback-must-not-lend-borrowed-storage]]).
- SAMELOOP's `sameloop_client_t` has no `is_active`, because its disconnect frees the client block directly instead of marking it inactive — so `send_to` can only check `!client || !client->recv_cb`. **What a guard can check depends on what that transport's state machine looks like.**

Criterion: **can the difference be derived from that transport's design goal?** If yes, it is design; if no, it is an omission.

## Gate status

- `client_churn`: four transports (UDP has no connection lifecycle and cannot run "disconnect").
- `send_to_target_guard`: five transports × null target.
- `payload_guard`: five transports × three entry points (`send` / `send_to` / `broadcast`) × both server and client directions.
- `udp_client_identity`: UDP only.

Cross-transport semantics **should be written table-driven and run on every transport by default**, never for a single one — cases 2, 5 and 6 were caught precisely because the test ran all five side by side.


## Timeline

- time: 2026-10-12T07:25:21
  kind: decision
  summary: "Created this page: 5 个平级传输会各自落后：修一处就去 diff 其余四处"
  source: created via brain create-page
  affects: [sibling-transports-must-be-diffed]

- time: 2026-10-12T07:25:21
  kind: decision
  summary: "本仓库反复出现的缺陷形态不是'写错了'，而是'只在一个传输里修对了'。5 个驱动共用一份 vtable 契约，语义必须一致，但没有任何机制强制它们一致——所以每一次修复都要拿去 diff 其余四个。"
  source: "commits ebf1ea2, 1ce8a11, 22ed29d, 6160c5c"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-10-12T07:25:21
  kind: decision
  summary: "6160c5c 补上 IPC 侧 uv_read_start：ebf1ea2 修 TCP 三条错误路径时只镜像了两条。加上 d8d749c 的三个未检查返回，本页记满四次'只修了一个传输'。"
  source: "commits 6160c5c, d8d749c"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-10-12T07:41:34
  kind: decision
  summary: "本仓库反复出现的缺陷形态不是'写错了'，而是'只在一个传输里修对了'。5 个驱动共用一份 vtable 契约，语义必须一致，但没有任何机制强制它们一致——所以每一次修复都要拿去 diff 其余四个。"
  source: "commits ebf1ea2, 1ce8a11, 22ed29d, 6160c5c, 35694e3"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-10-12T07:41:34
  kind: decision
  summary: "35694e3：send_to 目标校验，四条做了 SAMELOOP 没做，NULL 目标直接 segfault。第五次也是最能说明问题的一次——同一个 vtable 槽位的契约，靠人肉保持一致。"
  source: commit 35694e3
  affects: [sibling-transports-must-be-diffed]

- time: 2026-10-12T07:56:33
  kind: decision
  summary: "本仓库反复出现的缺陷形态不是'写错了'，而是'只在一个传输里修对了'。5 个驱动共用一份 vtable 契约，语义必须一致，但没有任何机制强制它们一致。修法分两种：传输特有的不变量补进每个驱动，跨传输的不变量提到入口层修一次。"
  source: "commits ebf1ea2, 1ce8a11, 22ed29d, 6160c5c, 35694e3, 306ce80"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-10-12T07:56:33
  kind: decision
  summary: "306ce80：第六次漂移，也是分层结论成型的一次。目标校验属传输、payload 校验属入口层——同构的两个缺陷，正确的修法层不同。"
  source: commit 306ce80
  affects: [sibling-transports-must-be-diffed]

- time: 2026-10-17T18:24:03
  kind: evidence
  summary: "第七次：TCP 在容量上限（UVBUS_MAX_CLIENTS=1024）时从连接回调直接 return，连接落在 accept 队列里\"连着一个空\"；改为 accept-and-close 给 FIN（d200429）。diff 其余四条的结论是它们都不需要同样的修法——UDP 没有 accept 队列、SAMELOOP 的 connect 是同步拒绝的、IPC/INPROC 的表不设上限。这是第一次\"diff 的结果是其余四条确实不该跟\"。"
  source: "commit d200429 + tests/acceptance/tcp_capacity.c"
  affects: [a-client-must-be-told-its-connection-died]

- time: 2026-10-17T18:24:03
  kind: note
  summary: "diff 产出的是候选，不是判决：每个差异还要单独做可达性论证。反例——先前列过「IPC 的 ipc_disconnect 缺 TCP 那样的 uv_is_closing() 守卫」。实测（teardown_orders + 拔掉 impl 置空的探针）表明 ipc_disconnect 的 impl 指针置空已经让第二遍不可达，加守卫是死代码，于是决定不加。同一位置还剩一处真实非对称：TCP 的 client 分支还会清 client->parent_transport，IPC 不清——但没有红测试够得着，留作已记录差异，不凭猜测改。"
  source: "tests/acceptance/teardown_orders.c + IPC impl 置空探针"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-10-28T14:05:26
  kind: note
  summary: "第八个漂移案例，且不在传输之间：uvrpc_client.c 调 uvbus_set_conn_close_handler() 没带 #include \"uvbus_internal.h\"，而 uvrpc_server.c 为同一个调用一直带着；tests/acceptance/connect_refund.c 用 _exit() 没带 <unistd.h>，同批的 client_sees_close.c 带着。信号不止三种——「同一个调用/同一个函数形状，一侧多一个 include」是第四个信号，而且它只在编译器版本变化后才变成硬错误（GCC 15 把 -Wimplicit-function-declaration 升级为 error）。diff 的范围应当包括 server↔client 与测试↔测试，不只是 5 个传输之间。"
  source: "2026-10-28 gh run 40641013547 + commits 1976080 与 connect_refund include 修复"
  affects: [sibling-transports-must-be-diffed, build-distribution-breakage]

- time: 2026-11-20T23:50:37
  kind: evidence
  summary: "第九个漂移案例（跨层）：payload 向量对齐到 8 后，UDP server 仍把 buf->base+4 的 4-mod-8 帧起点交给 RPC 层，64 位 payload 字段依旧未对齐；复制帧到对齐缓冲后修复，tests/acceptance/udp_payload_alignment.c 守住"
  source: "commit 502413a + src/uvbus_transport_udp.c + tests/acceptance/udp_payload_alignment.c"
  affects: [nested-payload-needs-aligned-frame-start, sibling-transports-must-be-diffed]

- time: 2026-11-26T11:05:17
  kind: decision
  summary: "按奥卡姆原则把 socket 三传输的 9 处重复构帧提取到 uvbus_frame_write；跨传输不变量只留一份，分配仍归调用方"
  source: "2026-11-26 src/uvbus_frame.h + design-philosophy.md"
  affects: [case-insensitive-handler-registration]

- time: 2026-11-26T11:05:17
  kind: evidence
  summary: "负控：前缀最高字节位移错一位后 boundary_values 变红；恢复后 207/207 ctest、CI 456 job 全绿"
  source: "2026-11-26 ctest + CI run 45745905381"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-12-08T12:03:23
  kind: decision
  summary: "第七次：uv_write/uv_udp_send 同步失败时，TCP 把 UV_ENOBUFS 映射为 UVBUS_ERROR_BUFFER_FULL（RPC 层再转成 TRANSPORT_BUSY），IPC 和 UDP 一律返回 UVBUS_ERROR_IO，调用方的背压处理在后者上永远不触发。已统一映射，并用 --wrap=uv_write/uv_udp_send 的新负向测试 review_write_failure 钉住：旧代码在 IPC/UDP 两条上红，新代码绿。"
  source: "2026-12-08 实际使用验证 / tests/acceptance/review_write_failure.c"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-12-16T00:55:05
  kind: evidence
  summary: "2026-12-16: 第八次漂移的镜像面是测试而非驱动。protocol_robustness 只喂 TCP；UDP 没有连接可杀，坏帧的痕迹只剩对端槽位。新增 udp_frame_guards（短于前缀/长度 0/超 64KB/前缀大于实际），断言 handler 不运行、客户端数不增、之后真实调用仍成功。变异负控：去掉 frame_size 上界后客户端数断言变红。build-verify 220/220。提交 eba9255"
  source: "2026-12-16 Quadra 任务 / udp_frame_guards"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-12-16T13:27:38
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [sibling-transports-must-be-diffed]

- time: 2026-12-18T15:05:57
  kind: evidence
  summary: "第十次漂移（send 方向）：uvbus_send 在 server 上，TCP/IPC/INPROC/SAMELOOP 都广播，UDP 返回 INVALID_PARAM。uvbus.h 一直写着 server-only 的广播语义，UDP 自己的 broadcast 也早就能用。补齐 UDP，并加五传输表驱动门禁 ServerSendReachesClientsOnEveryTransport（修复前只有 UDP 行红）。"
  source: "2c67155 + tests/unit/test_uvbus.cpp"
  affects: [sibling-transports-must-be-diffed]

- time: 2026-12-18T16:12:57
  kind: evidence
  summary: "uvbus_transport_tcp/udp 的 listen/connect 四处都丢弃了 uv_ip4_addr 的返回值。libuv 失败前先 memset sockaddr，坏 host 于是变成 0.0.0.0：listen 的通配 bind 成功并返回 OK（实际监听所有网卡），connect 静默连回环。两个 socket 传输同形，已统一校验并补 uv_tcp_connect 同步失败回滚；新增 address_validation（修复前四路径 rc=0 全红，修复后 -2），261/261。"
  source: commit 955d8ce / tests/acceptance/address_validation.c
  affects: [sibling-transports-must-be-diffed]

- time: 2026-12-18T16:19:32
  kind: evidence
  summary: "同一地址解析器的端口半边：TCP/UDP 都用 atoi，\"abc\" 变 0（listen 绑随机端口仍返回 OK），70000 被 htons 截断。改为 strtol + 1..65535 全段校验；address_validation 新增 7 行，修复前全红。261/261。"
  source: commit be76128
  affects: [sibling-transports-must-be-diffed]

- time: 2026-12-20T04:18:23
  kind: evidence
  summary: "第十一次漂移：TCP 读缓冲溢出修复(3491777)只改了 TCP，IPC 溢出分支仍在 reset 后继续用那条流。reset 无法重新对齐半帧，连接永不关闭且一直记在 server 台账。read_buffer_overflow 改为 TCP/IPC 表驱动，修复前 IPC 行红（留下客户端 + Invalid frame size），修复后绿；变异负控 ipc-overflow-reports-close 变红。UDP 已审计：无连接、下一个数据报从帧边界重新对齐，reset 属设计差异。"
  source: commit 56d4a84 / tests/acceptance/read_buffer_overflow.c
  affects: [sibling-transports-must-be-diffed]
