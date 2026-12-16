---
id: case-insensitive-handler-registration
title: "方法名大小写不敏感必须贯穿注册查重与查找"
category: decision
status: active
tags: [server, routing, correctness]
created: "2026-11-26T09:22:27"
updated: "2026-12-16T12:49:19"
---

<!-- compiled_truth -->
## Defect and criterion

The contract that method names are case-insensitive was honoured by `server_recv_callback` at lookup time (`uvrpc_server.c:201-215` lowercases the inbound name then `HASH_FIND_STR`), but `uvrpc_server_register`'s duplicate check used the original case (old `:425`) while storage used lowercase (old `:445`). Criterion: registering `echo` and then `Echo` must return `UVRPC_ERROR_ALREADY_EXISTS`; otherwise the second silently adds another key that compares equal, and routing is taken over by the later-registered handler.

Probe measurement (before fix): `reg lowercase 'echo' first: 0` / `reg uppercase 'Echo' second: 0` — both succeeded. This is a correctness defect of the library itself, unrelated to microservices/frameworks.

## Fix

In `src/uvrpc_server.c` the lowercasing is moved earlier, so the duplicate check and the insertion share the same `method_lower`; `HASH_FIND_STR(server->handlers, method_lower, entry)`. The storage contract is unchanged (still lowercase names). Any allocation failure frees `method_lower` first.

## Verification

- Probe (after fix): 0 / -13 (UVRPC_ERROR_ALREADY_EXISTS=-13)
- `failure_modes.c`'s `case_local_error_codes` gains three assertions: exact duplicate, lowercase then uppercase, uppercase then lowercase.
- Negative control: revert the duplicate check to the original `method` → the two case-variant assertions FAIL; restored, 207/207 ctest all green.

## Boundary

Applies only to server method registration. Per-call timeout, retry semantics and service discovery are framework/gateway-layer Non-goals (see [[tls-auth-deferred]] and the root `background`), untouched this round.


## Timeline

- time: 2026-11-26T09:22:27
  kind: decision
  summary: "Created this page: 方法名大小写不敏感必须贯穿注册查重与查找"
  source: "2026-11-26 探针 + failure_modes 负控"
  affects: [case-insensitive-handler-registration]

- time: 2026-11-26T09:22:27
  kind: decision
  summary: "记录 handler 重复注册的大小写漏洞、探针与修法"
  source: "2026-11-26 src/uvrpc_server.c + tests/acceptance/failure_modes.c"
  affects: [case-insensitive-handler-registration]

- time: 2026-11-26T09:22:27
  kind: evidence
  summary: "负控：查重改回原始大小写时两条大小写变体断言失败；探针修后 0/-13，全量 207/207"
  source: "2026-11-26 failure_modes + register_probe"
  affects: [case-insensitive-handler-registration]

- time: 2026-12-16T12:49:19
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [case-insensitive-handler-registration]
