---
id: uvbus-transport-abstraction
title: "UVBus：5 个平级传输驱动共用一份 vtable 契约"
category: decision
status: active
tags: [transport, architecture, uvbus]
created: "2026-09-28T17:09:45"
updated: "2026-12-16T13:29:20"
---

<!-- compiled_truth -->
UVBus is uvrpc's transport layer: one `uvbus_t` bus object + **one 7-slot vtable**, implemented as peers by 5 transport drivers (tcp / udp / ipc / inproc / sameloop). There is no distinction between a "primary transport" and a "fallback transport".

## The vtable contract (`include/uvbus.h:129-137`)

```c
typedef struct uvbus_transport_vtable {
    int  (*listen)(void* impl, const char* address);
    int  (*connect)(void* impl, const char* address);
    void (*disconnect)(void* impl);
    int  (*send)(void* impl, const uint8_t* data, size_t size);
    int  (*send_to)(void* impl, const uint8_t* data, size_t size, void* target);
    int  (*broadcast)(void* impl, const uint8_t* data, size_t size);
    void (*free)(void* impl);
} uvbus_transport_vtable_t;
```

The key convention: **every slot takes `void* impl`, not a concrete type**. Transport-specific state (`uv_tcp_t`, `uv_pipe_t`, sockets, sameloop's server entries) hides inside the impl struct, and the bus layer holds only a pointer. So adding a transport = adding one `.c` file + one line in the `create_transport()` switch, **without touching the bus, the RPC layer, or any call site**. This is the structural reason "5 transports implement the same semantics" can hold.

`listen` and `connect` are **two entry points into the same vtable**: a transport object either listens as a server or connects as a client, decided by the upper layer `uvbus_server_new` / `uvbus_client_new` (`include/uvbus.h:279,320`), not by different vtables. Callbacks (`recv_cb/connect_cb/close_cb/error_cb` + `recv_ctx/callback_ctx`) live on `uvbus_config` (`include/uvbus.h:140-158`) and are copied into `uvbus_transport` (`:159+`) — **not** set through setters like `uvbus_server_set_recv_callback()` (the setters some old docs describe do not exist).

## Dispatch path: who selects a transport, and by what

Two stages, easily confused, and **docs often get them wrong**:

1. **The RPC config layer infers an enum from the address prefix**: `src/uvrpc_config.c:65-77`, `inproc://`(9) / `ipc://`(6) / `tcp://`(6) / `udp://`(6) / `sameloop://`(11). No prefix keeps the current default. This is what the README's "selected by address prefix" refers to, and it **is accurate**.
2. **The bus layer dispatches on the enum**: the `create_transport()` switch at `src/uvbus.c:107-118`, calling the extern `create_{tcp,ipc,inproc,udp,sameloop}_transport(type, loop)` declared at `src/uvbus.c:19-23`.

That is: **the prefix is only configuration sugar; the real selection key is the enum**; `uvrpc_config_set_transport()` (`src/uvrpc_config.c:82`) can override it explicitly, in which case the prefix does not decide.

## sameloop: the only transport that "bypasses the kernel"

`src/uvbus_transport_sameloop.c:1-13` states its design principles: lock-free (single loop), direct callbacks via `uv_async`, **zero-copy (pass a pointer, copy no bytes)**. Difference from inproc: inproc is libuv's in-process byte channel (still copies messages, still has a buffer limit), while sameloop hands pointers between server/client objects within the same `uv_loop_t`, hence the lowest latency. The cost is at `src/uvbus_transport_sameloop.c:31`: `SAMELOOP_MAX_CLIENTS 64` — the connection count per server is a **fixed-size array**, not heap-grown; more than 64 same-loop clients get no graceful degradation. The file header also notes that `uv_async` is used instead of direct recursive calls to **prevent stack overflow from send→recv→send nesting**.

## Globality: the vtable is `static const`

Each transport file's vtable is a `static const` object, assigned **once** to the transport struct when the instance is created. Measured (`objdump -t`, see [[zero-threads-locks-globals]]): all 5 vtables land in `.data.rel.ro.local`, i.e. genuinely read-only data under PIE. **The only mutable file-scope global is `g_custom_allocator`** (`src/uvrpc_allocator.c:49`), gated by `UVRPC_DEFAULT_ALLOCATOR == UVRPC_ALLOCATOR_CUSTOM`. (Note: the CUSTOM allocator path has since been removed entirely; see [[zero-threads-locks-globals]].)

## Historical baggage already deleted

Before `ccd736a` there was also a **pre-uvbus transport** layer: `src/uv_transport.c`, `src/uv_transport_tcp.c`, `src/uv_frame.c`, `include/uv_transport.h`, `src/uvrpc_khash.h`. Its `uv_transport.h` declared `uv_transport_udp_create/ipc_create/inproc_create` with **no implementation at all**, and the files included only each other. All of it was deleted as of `9917c7e` (−1164 lines). **Any document mentioning `uvrpc_transport_t` / `uvrpc_transport_server_new` / `uvrpc_comm_type_t` / `uvrpc_transport_vtable_t` refers to this dead layer**, not to UVBus.

## Relationship to the registry

inproc / sameloop need "find the peer by name", and that state lives **neither in the transport objects nor in a global**, but in a per-loop registry (`loop->data`). See [[loop-data-registry-over-global-hash]].


## Timeline

- time: 2026-09-28T17:09:45
  kind: decision
  summary: "Created this page: UVBus：5 个平级传输驱动共用一份 vtable 契约"
  source: "git 1d2a944 → b149112 → af02fa9 (2026-02-14 → 02-16) + include/uvbus.h:129-137"
  affects: [uvbus-transport-abstraction]

- time: 2026-09-28T17:09:45
  kind: decision
  summary: "1d2a944 引入 message bus 路由组件，b149112 设计并实现 vtable 抽象层，af02fa9 完成抽象并接入 RPC 层"
  source: git 1d2a944 / b149112 / af02fa9
  affects: [uvbus-transport-abstraction]

- time: 2026-09-29T00:31:54
  kind: decision
  summary: "补齐 compiled_truth：7 槽 vtable 契约、enum 分发 vs 地址前缀分发、sameloop 零拷贝快路径、per-transport static const vtable"
  source: brain update-truth
  affects: [uvbus-transport-abstraction]

- time: 2026-09-29T03:57:31
  kind: note
  summary: "uvbus_config 的 timeout_ms / enable_timeout 与 uvbus_config_set_timeout() / _set_timeout_enabled() 已删除：五个传输没有一个读它们，vtable 里也从来没有超时槽。配置面收敛为 loop / transport / address + 四个回调 + 两个 ctx。tests/uvbus_test.c 的 Test 13（专测这两个 setter）一并移除"
  source: "2026-09-29 全量 grep src+include+tests 后删除"
  affects: [uvbus-transport-abstraction]

- time: 2026-09-29T09:49:58
  kind: evidence
  summary: "顺带发现既有缺陷（与本次 API 改动无关，已在基线 5c11cf3 上复现）：examples/test_sameloop 与 test_sameloop_multiclient 客户端收到 0 条消息——服务端收到了请求，响应没回到客户端。同 loop 上 sameloop_rpc_demo 与 test_sameloop_recursion 正常。这两个示例不在 ctest 里，所以一直没被发现"
  source: "git stash 到基线后重新构建并运行，同样失败 (2026-09-29)"
  affects: [uvbus-transport-abstraction]

- time: 2026-09-29T10:13:21
  kind: evidence
  summary: "SAMELOOP 响应丢失的根因不是注册表，是两个内存传输对 uvbus_send() 的语义不一致：INPROC 的 send 处理两个方向（服务端即发给所有客户端），SAMELOOP 只实现客户端→服务端，服务端调用时 impl.sameloop_client 为 NULL 直接段错误。两个示例又各自叠加了自己的 bug（从注册为 NULL 的 ctx 里取 bus 句柄；消息格式与 data[0] 解析对不上）。已让 sameloop_send 对服务端走与 broadcast 相同的路径，并把两个公共实现合并成一个函数"
  source: "tests/inproc_send_direction_test.c 在两种传输上覆盖双向；移除修复后该测试失败、恢复后通过 (2026-09-29)"
  affects: [uvbus-transport-abstraction]

- time: 2026-09-30T09:54:08
  kind: evidence
  summary: "缺陷（已修，src/uvbus_transport_tcp.c:629）：**TCP 的 handle->data 被两种类型读** —— on_server_connection:251 当 uvbus_transport_t* 读（正在监听时），on_server_close:357 当 uvbus_tcp_server_t* 读（关闭后）。一个指针满足不了两处，于是 tcp_free 先释放 transport，随后的关闭回调把已释放内存当 server 用 —— heap-use-after-free。修法照抄 UDP（452/461/583 本来就在关闭前把 data 改指 server）。关键教训：**UDP 做对了、TCP 做错了，而这个差异没有任何测试能抓到，只能靠读源码发现** —— 这正是跨度不变性要覆盖的东西。IPC 同样写法（listen_pipe.data = transport）目前无害，因为 uv_close 一律传 NULL 回调"
  source: "ASan + custom 分配器下 span_invariance 段错误；ASan 栈定位到 ref_dec / on_server_close（2026-09-30）"
  affects: [uvbus-transport-abstraction]

- time: 2026-09-30T09:54:08
  kind: evidence
  summary: "**CI 的 ASan job 只跑 2 个测试**（test_transport_lifetime + gtest 单元测试），17 个集成测试全部不在 ASan 下运行。后果：上面那个 TCP use-after-free 对 CI 完全不可见；另有一个**既有泄漏**（ASan 下 test_tcp 退出时泄漏 263,794 字节 = tcp server 结构 + 一个 client 结构 + host 串，同样也无人看见）。默认分配器下 UAF 不崩只是堆布局的运气，换 custom 分配器立刻段错误"
  source: ".github/workflows/ci.yml:107-112；ASan 下直接运行 test_tcp 复现泄漏（2026-09-30）"
  affects: [uvbus-transport-abstraction]

- time: 2026-09-30T10:30:27
  kind: evidence
  summary: "**引用计数配对错误**（已修，tcp_disconnect）：ref_init 把 server/client 的 ref_count 置 1，而关闭回调 on_server_close/on_client_close 会 ref_dec 到 0 释放；tcp_disconnect 又**多做了一次** ref_dec(server) 和 ref_inc(client)，使计数永远到不了 0 —— 每个 TCP 连接的结构体（内联读缓冲，262,728 字节）、server 结构体和 host 串全部泄漏。客户端路径（642 行）本来是对的，服务端路径多了这两次操作。判据：一个回调一个释放，不该两边都动"
  source: "ASan 报告：263,794 字节 / 6 次分配，栈在 on_server_connection:277、tcp_listen:481/476（2026-09-30）"
  affects: [uvbus-transport-abstraction]

- time: 2026-09-30T10:30:27
  kind: evidence
  summary: "**已确认但未修（需设计决策）**：`on_client_connect` 从 `req->data` 取 transport，而 `connect_req.data = transport`（tcp:578、ipc:438）。**在连接还在途时释放 client/transport，之后 loop 泵到该回调就会 use-after-free**。tests/integration/test_error_handling.c 的 Test 1 正是这个场景：连不存在的服务器 → 立即 `uvrpc_client_free` → 后续 `uv_run` 崩。真实应用「连不上就放弃并释放」就是这个行为，所以是库缺陷不是测试误用。UDP 无连接回调故不受影响。修法需要给 transport 加引用计数（create 时 +1，connect 在途 +1，tcp_free 与 on_client_connect 各 -1，归零才真释放），属于传输层生命周期契约的改动，不是补一个漏"
  source: "ASan 栈：on_client_connect:402 读已释放内存（tcp_free:919 释放）（2026-09-30）"
  affects: [uvbus-transport-abstraction]

- time: 2026-09-30T11:51:33
  kind: decision
  summary: "**传输与客户端改为 release 语义**（已实现并验证）：`struct uvbus_transport` 新增公开字段 `ref_count`（ABI 变化，0.x 无发布时最便宜）。约定：`vtable->free()` 是**释放**不是释放内存 —— 减一次引用，归零才真正销毁。连接在途时传输自持一份引用，由 `on_client_connect` 归还，所以「连接还在途就释放传输」变成**推迟销毁**而不是让回调读已释放内存。TCP 与 IPC 同时改（两者同一缺陷）。`struct uvrpc_client` 同样处理一层：它的 connect 回调带着自身指针。新契约一句话：**释放一个还有回调在途的对象，只是放下一份引用；必须泵 loop 回调才会真正执行**"
  source: "tests/integration/test_error_handling.c Test 1（连 127.0.0.1:99999 后立即 free）ASan 复现；修复后 ASan+detect_leaks 全量 110/110（2026-09-30）"
  affects: [uvbus-transport-abstraction]

- time: 2026-10-01T02:59:22
  kind: decision
  summary: "**SIGPIPE 会杀死进程（已修）**：服务端往客户端刚关闭的连接写响应时，内核抛 SIGPIPE，默认动作是终止进程。libuv 在 Linux 上只设 macOS 的 SO_NOSIGPIPE，所以信号照常送达；libuv 本身把同一失败以 UV_EPIPE 交给写回调，那才是调用方能处理的地方。**这不是罕见时序**——客户端超时、崩溃、掉网、负载均衡清理空闲连接都会走到这里；'客户端挂了就死的 TCP RPC 服务器'不是能上线的服务器。修法：create_transport 里对 socket 类传输（TCP/UDP/IPC）一次性 signal(SIGPIPE, SIG_IGN)，INPROC/SAMELOOP 不碰。代价是 SIGPIPE 是进程级的，对宿主应用有副作用（它不能再靠 SIGPIPE 处理自己的 socket）；但不装的代价是'建一个 TCP 传输就给全进程装了个能杀人的 handler'，更糟"
  source: "tests/acceptance/inflight_lifetime.c case 4；gdb 栈：__libc_write <- uv_try_write <- uv_write2 <- tcp_send_to <- uvrpc_request_send_response；去掉该行后测试退出码 141（2026-09-30）"
  affects: [uvbus-transport-abstraction]

- time: 2026-12-16T13:29:20
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [uvbus-transport-abstraction]
