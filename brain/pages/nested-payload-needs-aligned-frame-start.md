---
id: nested-payload-needs-aligned-frame-start
title: "嵌套 payload 的 8 字节对齐要求帧起点也对齐"
category: decision
status: active
tags: [protocol, transport, alignment, flatbuffers]
created: "2026-11-20T23:50:04"
updated: "2026-12-16T13:01:41"
---

<!-- compiled_truth -->
## Constraint (both layers required)

`RpcFrame.data` is opaque `[ubyte]`, and the business payload is another complete FlatCC buffer that the handler reads zero-copy. int64/double inside the payload are read through typed pointers, so the payload vector's data must be 8-aligned in the **final buffer**. That requires both layers at once:

1. `create_payload_vec` uses `flatcc_builder_create_vector(align=8)` to align the vector data to 8 relative to the **emission cursor** -- the half done in commit 502413a on 2026-11-20.
2. **The root's block_align must also be 8**. The generated `RpcFrame_start_as_root()` goes through `buffer_start(B,fid)` → `flatcc_builder_start_buffer(B,fid,0,0)`, block_align=0. So at finalize the 4-byte root offset shifts the vector -- already 8-aligned on the cursor -- to **offset 36 (4-mod-8)** in the final buffer, regardless of payload size or the vector align value (both 8 and 16 were tried). A handler reading the double in `scores[2]` does an unaligned load; UBSan reports `flatcc_endian.h:80 load of misaligned address`, x86 stays silent.

Fix: `src/uvrpc_flatbuffers.c` gains `start_frame()`, using `flatcc_builder_start_buffer(builder, 0, UVRPC_PAYLOAD_ALIGNMENT, 0)` + `uvrpc_RpcFrame_start()` in place of the three `start_as_root()` sites (request / response / response-more). Measured, the payload offset moves 36 → 40 (8-mod-8).

## The transport-side invariant still holds

Each transport must still deliver an 8-aligned frame start before `recv_cb`. The 4-byte length prefix exception on the UDP server is handled by copying into an aligned buffer (commit 502413a), see [[uvbus-transport-abstraction]]. This is the second half on the encoding side; neither layer alone is enough: fixing only the vector align is not enough, and neither is fixing only the transport alignment.

## Negative control and tests

- `generated_shapes` failed under UBSan before the fix (96 runtime-error lines at severity 1, 1/197 failing); after the fix, 0 runtime errors, 206/206.
- New `tests/acceptance/frame_payload_alignment.c`: three encoders × 40 payload lengths, asserting params are 8-aligned and double values intact; the negative control (block_align back to 0) reports 40 FAILs. Full run 207/207.
- Same shape as [[sibling-transports-must-be-diffed]]: all three encoders must be changed together, and missing any one leaves an unaligned path.


## Timeline

- time: 2026-11-20T23:50:04
  kind: decision
  summary: "Created this page: 嵌套 payload 的 8 字节对齐要求帧起点也对齐"
  source: "commit 502413a + tests/acceptance/udp_payload_alignment.c"
  affects: [nested-payload-needs-aligned-frame-start]

- time: 2026-11-20T23:50:04
  kind: decision
  summary: "记录跨层对齐不变量：编码器保证 payload 相对帧起点 8 对齐，每个 transport 必须交付 8 对齐的帧起点；UDP server 的 4 字节前缀是例外，已复制到对齐缓冲"
  source: "commit 502413a + tests/acceptance/udp_payload_alignment.c"
  affects: [nested-payload-needs-aligned-frame-start]

- time: 2026-11-25T09:39:07
  kind: decision
  summary: "补上第二半：root block_align=0 让 4 字节 root offset 把 payload 平移成 4-mod-8；三处编码器统一 start_frame(block_align=8)"
  source: "2026-11-24 generated_shapes UBSan + frame_payload_alignment"
  affects: [nested-payload-needs-aligned-frame-start]

- time: 2026-11-25T09:39:08
  kind: reversal
  summary: "反转'对齐已修复'：原修复只对齐向量数据，漏了 root block_align=0；4 字节 root offset 使 payload 落在 4-mod-8"
  source: "2026-11-24 generated_shapes UBSan + probe params_off=36"
  affects: [nested-payload-needs-aligned-frame-start]

- time: 2026-11-25T09:39:08
  kind: evidence
  summary: "start_frame(block_align=8) 后 params_off 36→40；generated_shapes UBSan 0 runtime error，新增 frame_payload_alignment 负控 40 FAIL，206→207 全绿"
  source: "2026-11-24 build-ubsan + build-grpc ctest"
  affects: [nested-payload-needs-aligned-frame-start]

- time: 2026-12-16T13:01:41
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [nested-payload-needs-aligned-frame-start]
