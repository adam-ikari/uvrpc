---
id: ring-buffer-over-uthash
title: "客户端回调路由：环形缓冲数组取代 uthash"
category: decision
status: active
tags: [performance, data-structure, client]
created: "2026-09-28T17:08:39"
updated: "2026-12-16T13:22:30"
---

<!-- compiled_truth -->
The client routes callbacks for in-flight requests by **direct array addressing**, not a hash table: `idx = msgid & (max_pending_callbacks - 1)`. Decided in `bee4207` (2026-02-14), it is the most straightforward "trade address arithmetic for table lookup" on the hot path.

## Current structure and capacity

`pending_callback_t` now holds only `msgid / callback / ctx / deadline_ms` (the old generation / method / poll_timer / is_polling / last_activity / client were all deleted; see the 2026-09-29 reversal in the timeline; 208B → 24B per in-flight entry). In the client, `pending_callback_t**` holds one pointer per slot.

A power of two is **not an optimization preference but a correctness prerequisite**: modulo via `& (n-1)` only holds when n is a power of two. `uvrpc_config_set_max_pending_callbacks()` validates `max_pending >= 64 && (n & (n-1)) == 0 && n <= UVRPC_MAX_PENDING_CALLBACKS` and silently falls back to the default otherwise. Current constants (`include/uvrpc.h`): `UVRPC_DEFAULT_PENDING_CALLBACKS = 1<<10` (1,024 slots ≈ 8 KiB), `UVRPC_MAX_PENDING_CALLBACKS = 1<<22`, `UVRPC_MAX_CONCURRENT_REQUESTS = 100`.

On 2026-11-24 the default dropped from `1<<16` (512 KiB) to `1<<10`: interleaved same-machine A/B median latency 25.57 vs 26.21 us (no difference within noise), peak RSS 3,184 → 2,676 KiB. The ring is a routing table, not a quota: when raising `max_concurrent` to around a thousand or more, raise the ring too, or a collision returns `UVRPC_ERROR_CALLBACK_LIMIT`. For measurements and the gate see [[pending-ring-size-balance]].

## Why not uthash

The array path is one address computation plus one pointer dereference; uthash needs a hash function, bucket walking and a comparison on every `HASH_FIND`. Arbitrary key lookup is not needed here: msgid increments locally and contiguously, the modulo naturally fills the array, and key→slot is a pure function. The return path is the same: the response frame carries the msgid, and the same formula locates the same slot.

## A collision means "full", not "grow"

When a slot is occupied it does **not block, retry, or pick another slot**; it simply `return UVRPC_ERROR_CALLBACK_LIMIT` (fail-fast, consistent with [[zero-threads-locks-globals]]). The modulo makes "full" an illusion: two msgids collide whenever their difference is a multiple of capacity, so the ring is only an upper bound, not a quota. Precise limiting comes from `max_concurrent`, see [[pending-buffer-as-concurrency-control]].

## uthash has not left the project

"Replacing uthash" applies only to the client's in-flight callback path. uthash is still used in `src/uvrpc_server.c` (method name → handler) and `src/uvrpc_idmap.c` (gateway msgid ↔ local msgid). There the keys are not under local control and the capacity is unpredictable, which is exactly where a hash table belongs. Documentation saying "UVRPC does not use uthash" or "uthash is a required dependency" is one-sided either way.


## Timeline

- time: 2026-09-28T17:08:39
  kind: decision
  summary: "Created this page: 客户端回调路由：环形缓冲数组取代 uthash"
  source: "git bee4207 (2026-02-14) + include/uvrpc.h:88-97"
  affects: [ring-buffer-over-uthash]

- time: 2026-09-29T00:33:19
  kind: decision
  summary: "补齐 compiled_truth：msgid 取模直址数组取代 uthash、容量 2 的幂契约、批次路径两处不一致、uthash 仍在 server/idmap"
  source: brain update-truth
  affects: [ring-buffer-over-uthash]

- time: 2026-09-29T02:27:22
  kind: note
  summary: "纠正文档流传的内存收益数字：'24B vs 80B/条目、省 83%' 不成立。数组是 pending_callback_t** ——每槽只是一个指针（默认 1<<16 槽 ≈ 512KB），每个在途请求另 calloc 一个 208B 条目，其中 152B 是被内嵌的 uv_timer_t 占掉的（而轮询路径本身是死代码，见 [[pending-buffer-as-concurrency-control]]）。真实收益是 O(1) 位与路由与无哈希桶，不是每条目更小；想压到 24B 得把 poll_timer 从条目里移走"
  source: "2026-09-29 实测：按 src/uvrpc_client.c:42-52 的字段定义编译 sizeof 探针 => pending_callback_t=208B, uv_timer_t=152B"
  affects: [ring-buffer-over-uthash]

- time: 2026-09-29T03:57:31
  kind: reversal
  summary: "条目字段被裁到只剩路由需要的三个：generation / method / poll_timer / is_polling / last_activity / client 全部删除（从未有读取点）。208B → 24B 每在途请求，内嵌 uv_timer_t 消失，于是'把 poll_timer 移走才能到 24B'这条建议直接实现了。附带效果：顺序 ping-pong 的 INPROC 往返从 ~23 µs 降到 ~2.5 µs（同一容器、空载），说明每请求 208B calloc 与 timer 字段触碰不是免费的"
  source: "2026-09-29 实施：sizeof 探针重测 pending_callback_t=24B；105/105 ctest + quota 单测通过"
  affects: [ring-buffer-over-uthash]

- time: 2026-11-24T15:15:46
  kind: decision
  summary: "同步已删除的字段与 1<<10 新默认；记录内存/延迟平衡实测"
  source: "2026-11-24 include/uvrpc.h + interleaved A/B"
  affects: [ring-buffer-over-uthash]

- time: 2026-11-24T15:15:46
  kind: evidence
  summary: "默认 ring 1<<16→1<<10：交错 A/B 延迟 25.57 vs 26.21 us（噪声内），峰值 RSS 3,184→2,676 KiB"
  source: "2026-11-24 include/uvrpc.h + 5 对交错 A/B"
  affects: [deadline-sweep-index, pending-ring-size-balance]

- time: 2026-12-16T00:04:20
  kind: evidence
  summary: "2026-12-15: msgid 32 位回绕（UINT32_MAX → 1，跳过 0）与 set_start 此前无测试，已补；删回绕跳过代码后测试变红。build-verify 219/219、ASan MsgIDTest 10/10"
  source: "2026-12-15 Quadra 任务 / test_msgid"
  affects: [ring-buffer-over-uthash]

- time: 2026-12-16T13:22:30
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [ring-buffer-over-uthash]
