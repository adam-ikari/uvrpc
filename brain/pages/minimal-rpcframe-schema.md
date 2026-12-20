---
id: minimal-rpcframe-schema
title: "线格式：单个 RpcFrame 表承载全部 RPC 语义"
category: decision
status: active
tags: [protocol, schema, flatbuffers]
created: "2026-09-28T17:09:45"
updated: "2026-12-20T13:30:14"
---

<!-- compiled_truth -->
UVRPC's wire format is deliberately minimal: **one** `table RpcFrame` under `namespace uvrpc`, four fields, `root_type RpcFrame`.

```
msgid:  uint32     // routing key; the ring buffer array is indexed by it modulo (see [[ring-buffer-over-uthash]])
type:   uint8      // 0=Request, 1=Response(last frame), 2=ResponseMore(streaming, more follow), 3=ResponseError
method: string     // used only by Request
data:   [ubyte]    // Request arguments / Response result
```

Five decision points:

1. **One frame for everything**: regular RPC, Oneway, Stream (multiple responses) and Broadcast all reuse the same structure, distinguished by `type` and `method`. There is no error-frame-specific struct and no Unknown type (removed in `d2cf72c`).
2. **`data` is opaque `[ubyte]`**: the business payload is serialized separately by FlatCC and stuffed into `data`. Handlers therefore get a raw byte pointer they can read zero-copy -- the framework layer does not understand the payload, which is exactly the semantics wanted when replacing msgpack (see [[uvrpc-tech-stack-lineage]]). Cost: the `method`/`data` pointers **are only valid during the handler callback** (stated in `include/uvrpc.h:248`); anything crossing a callback boundary must copy.
3. **`type=1` vs `type=2` is the entire Stream protocol**: the server sends several `ResponseMore` frames for the same msgid and ends with `Response`. The client needs no session state machine.
4. **Errors have their own frame type, and it must be used**: `type=3` (`UVRPC_FRAME_TYPE_RESPONSE_ERROR`), payload is an `int32` status code followed by the message bytes (no length word). `uvrpc_encode_error()` is the only producer, and every failure path of `uvrpc_request_send_response()` goes through it. Error codes and messages **must not** be sent as `type=1` `data`: the client interprets by `type`, so `resp->status` becomes `UVRPC_OK` and the caller receives a `[code, message]` blob it believes is a payload -- refusal and reply become indistinguishable, and distinguishability is the only reason refusal exists. The server's max_clients refusal branch was once written exactly that way (fixed in `5920642`, gate `tests/acceptance/refusals.c`); the correct sibling path in the same file had used the right encoder all along: **producer drift within one file**, not a wire-format change.
5. **Oneway is not a wire-format concept, it is a local client decision** (measured in `src/uvrpc_client.c:634-673`): `uvrpc_client_call_oneway` encodes a `type=0` Request frame **identical** to a regular call; the only difference is that it does not occupy a ring-buffer callback slot. **Implication**: neither the server nor a packet capture can tell oneway from regular; if the server replies to a oneway request, the frame is dropped for lack of a slot rather than treated as a protocol error. Do not expect the wire to be able to express "do not reply" when designing new semantics.

A sixth decision point (added 2026-09-29): **the frame buffer's allocator ownership belongs to flatcc, not uvrpc**. The bytes returned by `uvrpc_encode_*()` come from `flatcc_builder_finalize_buffer()`, and flatcc's builder uses its own allocator (`flatcc_builder_default_alloc`, malloc by default), not wired to the `uvrpc_alloc` hooks. The contract is therefore: **any encode output may only be freed with `free()`, never handed to `uvrpc_free()`**. The library itself always goes through `uvrpc_free_encoded()` (a `free()` wrapper in `src/uvrpc_flatbuffers.h`; all 17 call sites use it). This is not pedantry: under the system allocator both are the same source and the difference is invisible, but under mimalloc it is a cross-heap free (the custom build at the time measured 8 per round trip).

**Nothing guards this boundary now, and a guard cannot be added** (checked 2026-10-29). The former guard, `tests/allocator_ownership_test.c`, was registered for custom builds, but the CUSTOM allocator path was removed entirely in `687418f`, so that condition is unreachable, and the test's `pool_alloc/pool_free` could never be installed by any entry point -- an impossible-to-fail check, now deleted. Neither surviving configuration can observe a violation: under the system build `uvrpc_free()` is `free()` anyway (no cross heap); under mimalloc it is **silent** -- measured, `mi_free()` on a `malloc()`-returned pointer does not error and exits 0. So the contract is maintained structurally: when changing a free site, recognize `uvrpc_free_encoded()`, not `uvrpc_free()`; `uvrpc_encode_*()` is not public API (it lives in `src/`, not `include/`), so the risk is contained inside the repo.

**Why not route flatcc through `uvrpc_alloc`**: flatcc is precompiled as the static library `deps/flatcc/lib/libflatcc.a` (`scripts/setup_deps.sh`), so changing its allocator would mean either (a) adding `-DFLATCC_REALLOC=uvrpc_realloc` for the whole builder.c in `setup_deps.sh`, which makes libflatcc.a depend back on libuvrpc.a -- and `uvrpc_merged` folds both into one `libuvrpc_full.a` with `ar x`, and GNU ld does not guarantee convergence on circular references within a single archive; or (b) copying `flatcc_builder_default_alloc` into `src/uvrpc_flatbuffers.c` with `uvrpc_realloc`, 40 lines that would drift out of sync as flatcc upstream evolves. Both cost more than "just use `free()`", and would make the generated client.c and the repo examples (all of which write `free()`) collectively wrong. **Implication**: users switching allocators (`system` / `mimalloc`) need not worry -- the framework's own memory uses the selected allocator and frame buffers use libc, each path closed on its own.

A naming pitfall from the past: `params` → `data` (`f77d728`); changing a schema field name changes the generated reader/builder symbols, so the DSL and hand-written code must be updated together.


## Timeline

- time: 2026-09-28T17:09:45
  kind: decision
  summary: "Created this page: 线格式：单个 RpcFrame 表承载全部 RPC 语义"
  source: "schema/rpc.fbs + git 8babf1a / d2cf72c / f77d728 (2026-02-28)"
  affects: [minimal-rpcframe-schema]

- time: 2026-09-28T17:11:51
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [minimal-rpcframe-schema]

- time: 2026-09-29T05:22:58
  kind: decision
  summary: "帧缓冲区的分配器归属：flatcc 拥有 uvrpc_encode_*() 的输出，释放走 uvrpc_free_encoded()（即 free()），不走 uvrpc_free()"
  source: "src/uvrpc_flatbuffers.h, tests/allocator_ownership_test.c, docs/api/generated-api.md (2026-09-29)"
  affects: [minimal-rpcframe-schema, uvrpc-tech-stack-lineage]

- time: 2026-09-29T05:23:09
  kind: decision
  summary: "加入帧缓冲区的分配器归属规则：flatcc 拥有 encode 输出，释放走 uvrpc_free_encoded()"
  source: "src/uvrpc_flatbuffers.h + tests/allocator_ownership_test.c (2026-09-29)"
  affects: [minimal-rpcframe-schema]

- time: 2026-09-30T13:33:19
  kind: evidence
  summary: "**远程可触发的越界读（已修）**：三处解码只检查 size>=8 就调用生成的 as_root()，而 flatcc 生成的读取器**不做任何边界检查** —— 缓冲区只要'看起来像'根表，后续就按对端选定的偏移解引用。其中 uvrpc_get_frame_type 最弱（只检查 size<1）且在**每个响应的客户端路径上**都跑，所以恶意/损坏的服务端同样能触发。修法用 flatcc 自带校验器（-v 生成 rpc_verifier.h，三处统一走 verified_root）。校验器在 libflatccrt.a 里，此前项目没链接；现在链接并一并折进 libuvrpc_full.a（合并脚本本来就收多个归档，不影响分发设计）。证据：校验器打桩后 tests/acceptance/protocol_robustness.c 退出码 139（段错误），正是修复前的行为"
  source: "裸 TCP 探针 + gdb（uvrpc_decode_request <- server_recv_callback <- on_client_read）；六类畸形载荷（2026-09-30）"
  affects: [minimal-rpcframe-schema]

- time: 2026-10-01T04:10:20
  kind: evidence
  summary: "**负载上限：限制作用在编码后的帧而非载荷，且编码开销不是常数**（实测：0 字节载荷→帧 38、1 字节→51、100 字节→48，属 FlatBuffers 对齐），所以'最大载荷 = 65536 - 48'只是近似。三种传输的实测边界**各不相同且可复现**：TCP 65488、IPC 65484、UDP 65452（同一次 run 内二进制搜索，确定性；连跑两次结果完全一致）。三者执行的是同一个 UVBUS_DEFAULT_MAX_FRAME_SIZE，落点不同只因各自停止尺寸处的编码开销不同；UDP 少得最多，符合它是数据报协议、有低于帧上限的自身天花板。**实际后果：跨传输统一的安全载荷上限是三者中最低的 65452，不是 TCP 的 65488** —— 按 TCP 边界选尺寸的应用，换到 UDP 或 IPC 上会静默收不到响应。另外 UVBUS_MAX_FRAME_SIZE（1MB）定义了但全库无引用，是'看起来像上限的死常量'；文档若称 1MB 为硬上限即不成立"
  source: "tests/acceptance/payload_bounds.c；三传输独立二分探针，两次复跑一致（2026-09-30）"
  affects: [minimal-rpcframe-schema]

- time: 2026-10-01T05:58:31
  kind: reversal
  summary: "**调错方法名会返回成功**（已修，2026-09-30）。服务端把失败编码进**响应帧的 payload**（裸魔数 int32 2 + 消息文本），客户端 `resp.error_code = 0` 是无条件的、从不解析该 payload —— 于是调不存在的方法得到 `status=0, error_code=0, result_size=20`，「结果」是 `\x02\x00\x00\x00Method not found` 的 ASCII 原文。**看起来完全不像错误**：任何检查 status 再解析 result 的代码会把 4 字节整数 + 15 字节文本当类型化响应读。空方法名同样。根因：错误帧与结果帧是同一个帧，而 payload 无法自证 —— handler 完全可以合法返回 int32+文本。修法：新增 `UVRPC_FRAME_TYPE_RESPONSE_ERROR = 3`（此前 type 只有 0/1/2 且全是魔数无常量），服务端走 `uvrpc_encode_error()`，客户端在读 payload **之前**先按 frame_type 判别，错误帧解出 error_code/error_message、置 status、result_size 归零。同时修 `uvrpc_response_send_error()`（公开 API，同一缺陷）。**附带修一个会静默拖垮客户端的坑**：槽位只在 `frame_type == 1` 时释放，错误帧（3）不释放 —— 回调跑了但名额不归还，配额逐渐耗尽直至拒绝所有调用。错误是完整答案，必须与 type=1 一同释放。服务端魔数 2 改为 `UVRPC_ERROR_NOT_FOUND` (-12)。**线格式变更**：新服务端配旧客户端仍表现为「成功携带错误字节」，反之旧服务端配新客户端错误帧被忽略（静默）；0.x 无 tag 无 release，此刻改最便宜"
  source: "tests/acceptance/failure_modes.c；裸探针实测 status=0/error_code=0/result_size=20（修复前）；非空转：错误帧退回普通帧 → 5 项失败，槽位不释放 → 3 项失败（2026-09-30）"
  affects: [minimal-rpcframe-schema]

- time: 2026-10-01T11:29:08
  kind: evidence
  summary: "**架构文档的行号引用大面积漂移 —— 已修**（2026-09-30）。写脚本扫 docs/ 下所有 `src/*.c:N` / `include/*.h:N` 引用，逐条核对是否指向真实代码，**16 条可疑、14 条确认漂移**。最严重的一类是指向无关内容：`include/uvrpc.h:182` 实际是注释结束符（被引用为 `uvrpc_handler_t` 的 typedef 位置，真实在 :200）；`include/uvrpc.h:465` 实际是 `@param server`（被引用为 `uvrpc_response_send`，真实在 :528）；`include/uvrpc.h:505` 实际是注释（被引用为 `UVRPC_ERROR_NOT_CONNECTED`，真实在 :54）；`src/uvrpc_client.c:146` 实际是空行（被引用为 msgid 取模，真实在 :250）。**我改客户端错误帧处理时新增了约 145 行，把大批引用顶走了**。修正后剩余 2 条经人工确认是有意引用注释开头。**判据**：行号引用是架构文档的证据链，指向空行或注释结束符时等于没有证据 —— 这与「文档承诺不存在的东西」是同一类问题，值得定期用脚本核对而非逐个人读。另修 `docs/api/generated-api.md` 两处过时示例：`create_server` 少了 registry 参数、`create_client` 少一个参数（真实 5 个：loop/address/registry/callback/ctx）。**注意区分**：`flatcc_builder_finalize_buffer` 配 `flatcc_builder_free` 与配 `flatcc_builder_aligned_free` **两种都对**（后者是 stable free），代码库 86/63 混用，模板用后者，文档用前者 —— 不是 bug，未改"
  source: "脚本核对 docs/ 全部行号引用 + 逐条语义比对（2026-09-30）"
  affects: [minimal-rpcframe-schema]

- time: 2026-10-17T17:16:51
  kind: decision
  summary: "错误有独立帧类型 type=3，且必须用它：把错误塞进 type=1 会让拒绝看起来像成功"
  source: "src/uvrpc_flatbuffers.c(uvrpc_encode_error) + src/uvrpc_server.c(拒绝分支) + tests/acceptance/refusals.c, commit 5920642"
  affects: [minimal-rpcframe-schema]

- time: 2026-10-29T20:18:43
  kind: decision
  summary: "第六个决策点仍在讲「mimalloc 与 custom 构建下就是跨堆释放」并把 allocator_ownership_test 当现存守护，还留着一句「自定义分配器的用户不必担心」。更正为当前事实：CUSTOM 路径已随 687418f 删除，该测试不可能失败已删；跨堆释放在两个现存配置下都观测不到（system 下不存在跨堆，mimalloc 下 mi_free() 对 malloc 指针静默、退出码 0，实测），契约靠 uvrpc_free_encoded() 的结构维持，且 uvrpc_encode_*() 不是公开 API。"
  source: "2026-10-29 mi_free(malloc()) 实测 + 删除失效门禁"
  affects: [minimal-rpcframe-schema]

- time: 2026-12-16T13:01:07
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [minimal-rpcframe-schema]

- time: 2026-12-20T13:30:14
  kind: evidence
  summary: "2026-12-20 复测负载边界: TCP 65480、IPC 65480、UDP 65440（spread 40，两次运行一致），跨传输安全上限是 65440；本页此前的 65488/65484/65452 与 65452 已过期。tests/acceptance/payload_bounds.c 的注释同步更新（d94396f），并注明以运行输出为准。"
  source: "commit d94396f / payload_bounds 两次运行"
  affects: [minimal-rpcframe-schema]
