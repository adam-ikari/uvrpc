---
id: broadcast-delivery-holds-references
title: "广播投递要持引用：内联回调可以断开还没轮到的客户端"
category: decision
status: active
tags: [transport, inproc, sameloop, reentrancy, lifetime]
created: "2026-12-19T23:38:45"
updated: "2026-12-19T23:39:08"
---

<!-- compiled_truth -->
## Constraint

Both in-process transports deliver a broadcast by calling each client's `recv_cb` inline, on the sender's stack. That callback is the RPC layer's dispatch: it runs handlers, and a handler can disconnect any client -- including one the delivery loop has not reached yet. So the loop can neither walk live state nor trust raw pointers copied out of it.

## The two shapes

- **SAMELOOP** iterated `server->clients[]` directly. Disconnect does swap-with-last and `client_count--`, so an unvisited client could move behind the cursor and never receive the message. Deterministic: a callback that frees its own client makes the next client miss the broadcast.
- **INPROC** snapshotted the array, which fixed the list mutation but not the lifetime. The snapshot held raw `inproc_client_t*`; disconnecting another client dropped its last reference and freed it, and the next iteration read `is_active` from freed memory (valgrind: Invalid read of size 4).

## Rule

Snapshot the recipient list and hold one reference on every entry for the duration of delivery; release after the loop and free whatever was disconnected meanwhile. Never free a block that a delivery loop can still reach.

- INPROC already has `ref_count`: bump each snapshot entry, decrement after the loop.
- SAMELOOP is zero-heap by design: the snapshot is a stack array (`SAMELOOP_MAX_CLIENTS`), and `dispatch_refs` / `free_pending` defer the free to the loop's release pass.

## How to test it

The disconnect happens inside the callback, so the test is a raw uvbus client whose recv callback frees a bus. Assert both clients still receive when a callback frees itself (deterministic red on SAMELOOP before the fix), and run the "frees the other client" case under valgrind/ASan -- INPROC's use-after-free is invisible in a plain run.


## Timeline

- time: 2026-12-19T23:38:45
  kind: decision
  summary: "Created this page: 广播投递要持引用：内联回调可以断开还没轮到的客户端"
  source: tests/acceptance/broadcast_callback_disconnect.c
  affects: [broadcast-delivery-holds-references]

- time: 2026-12-19T23:39:08
  kind: decision
  summary: "广播投递循环不能信任活数组或裸快照：内联回调会断开并释放客户端，必须快照并逐项持引用"
  source: "commit fix(inproc,sameloop) broadcast snapshot"
  affects: [broadcast-delivery-holds-references]
