---
id: callback-hold-refunded-on-synchronous-refusal
title: "为回调预留的引用，必须在同步失败路径上退还"
category: decision
status: active
tags: [lifetime, refcount, async, client, uvbus]
created: "2026-10-15T03:49:12"
updated: "2026-12-18T16:57:50"
---

<!-- compiled_truth -->
## Constraint

Any pattern of "**take a reference first, wait for the callback to return it**" must guarantee that both exit paths **return it once each, and only once**:

1. The callback arrives → the callback returns it;
2. The call is **synchronously** refused and the callback never comes → the refusal path returns it.

Miss path 2 and the reference is permanently 1 too high: the free function stops at 1 and the object is never destroyed. And this **does not show up as a crash**: the block simply "is never handed back", and with a handle it also keeps the loop from closing.

## Why the synchronous path is the easiest to miss

Because the success path is asynchronous: take ref → call connect → return OK → the callback runs later. The mental timeline of whoever writes it is "the callback will come", and the comments say so. **A synchronous failure breaks that premise, but it looks exactly like an asynchronous failure** (the same `if (err != OK) return`), so it is easy to skim past in review.

The instance in this repo (`src/uvrpc_client.c`):

- `uvrpc_client_connect()` does `client->ref_count++` first, with a comment saying "hold for the pending callback";
- `--ref_count == 0 → client_destroy()` in `client_connect_callback()` is the **only** return point;
- but when `uvbus_connect()` refuses synchronously, both functions just `return UVRPC_ERROR_TRANSPORT`, with **no return**;
- `uvrpc_client_free()`'s `--ref_count` only accounts for the one from `uvrpc_client_create()`, so it stops at 1.

The consequence chain: the client, together with `uvbus_t`, the address and the scheduler, is never released; the scheduler's handle stays on the loop and `uv_loop_close()` returns non-zero.

## Reachability: the "slowest" of the five transports is the one that provides the gate

SAMELOOP's server table holds 64 entries; the 65th connect returns `UVBUS_ERROR_MAX_CLIENTS` **synchronously inside** `uvbus_connect()`, and the callback does not run. So **the same call has two outcomes, differing only in "whether the callback happens to arrive"** — which is exactly why the accounting must be symmetric, rather than "the success path is tested, that's enough". TCP / IPC / UDP connect asynchronously and never reach this branch.

## Current approach

Converge "return the reference" into one function (`client_drop_connect_hold()`), called by **the callback and both refusal paths**. "Exactly once" then becomes one fact instead of three lines that must be kept in sync. Which path should return it is decided by the return value of `uvbus_connect()`: a refusal means no callback, and the two never happen together.

## Gate (2026-10-15)

`tests/acceptance/connect_refund.c`, **one round per entry point** (`uvrpc_client_connect` and `uvrpc_client_connect_with_callback` are two independent code paths, each needing its own evidence).

- Plain entry point: the leaked client scheduler handle makes `uv_loop_close()` return non-zero — **it goes red even without valgrind**.
- memcheck: 525,144 bytes definitely lost.
- Regression matrix: revert only the `connect_with_callback` fix → round 1 green, round 2 red, **each fix is load-bearing independently**.
- The hard-coded 64 is deliberate: if the table ever grows, the 65th connect starts succeeding and that round fails loudly instead of the test quietly falling asleep.

## Same family

[[callback-must-not-lend-borrowed-storage]] covers "how long must a handed-out pointer live"; this page covers "who returns a taken reference" — both are callback accounting, but in opposite directions.


## Timeline

- time: 2026-10-15T03:49:12
  kind: decision
  summary: "Created this page: 为回调预留的引用，必须在同步失败路径上退还"
  source: created via brain create-page
  affects: [callback-hold-refunded-on-synchronous-refusal]

- time: 2026-10-15T03:49:32
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [callback-hold-refunded-on-synchronous-refusal]

- time: 2026-12-16T12:47:15
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [callback-hold-refunded-on-synchronous-refusal]

- time: 2026-12-18T16:48:11
  kind: evidence
  summary: "同一同步拒绝路径上的第二份资源：connect_with_callback 存的 callback/ctx 只有 client_connect_callback 会清，拒绝时没有回调，留下的是已武装的回调。之后普通 connect 成功会调用它，ctx 可能已释放（commit f71ab5c）。修复在退引用之前清空；connect_refund 新增一轮（64 槽满 → 第 65 个带回调被拒 → 释放一个 → 普通 connect 重试），修复前红。261/261。"
  source: commit f71ab5c / tests/acceptance/connect_refund.c
  affects: [callback-hold-refunded-on-synchronous-refusal]

- time: 2026-12-18T16:57:50
  kind: evidence
  summary: "同一不变式再下一层（uvbus.c）：connect_with_callback 覆盖 transport 的 connect_cb/ctx，同步拒绝时不恢复，之后普通 uvbus_connect 成功会调用过期回调。现在保存旧值、非 OK 时恢复；UVBUSTest.ConnectCallbackFromARefusedAttemptDoesNotFireLater 修复前红，mutation uvbus-connect-cb-restore 已验证。262/262（commit cef0298）。"
  source: commit cef0298 / tests/unit/test_uvbus.cpp
  affects: [callback-hold-refunded-on-synchronous-refusal]
