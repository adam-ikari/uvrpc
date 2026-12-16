---
id: server-stop-is-admission-not-unbind
title: "uvrpc_server_stop() 关的是会话准入，不是监听器"
category: decision
status: active
tags: [server, transport, api-design, protocol]
created: "2026-10-17T17:17:14"
updated: "2026-12-16T13:25:59"
---

<!-- compiled_truth -->
## Constraint

The documented contract of `uvrpc_server_stop()` is **"Stops accepting new connections but allows existing connections to complete."** The implementation only wrote `server->is_running = 0`, and `is_running` had exactly one read site in the whole tree — the early return at the top of `uvrpc_server_start()` that makes a second start a no-op. The serving path never looked at it, so a "stopped" server kept listening, kept accepting and kept answering; the only observable effect of the flag was making the next start call listen again (the kernel turned it away with EADDRINUSE). Fixed 2026-10-17 (`73fd203`), gate `tests/acceptance/refusals.c`.

## Refuse at the admission layer, do not close the listener

The two halves of the contract land on two layers:

- **"Does not accept new connections" = RPC session admission**: in `server_recv_callback`, `is_new_client && !is_running` takes **the same** rejection branch as "server full", the same gate with a different code (`UVRPC_ERROR_INVALID_STATE` vs `UVRPC_ERROR_MAX_CLIENTS`) and one sentence changed. **Use the rejection branch rather than just dropping**: dropping leaves the client hanging on a server that will never answer; a rejection is an answer it can receive. This also requires the rejection frame to be an error frame (see decision point 4 of [[minimal-rpcframe-schema]]), otherwise the client reads `UVRPC_OK`.
- **"Existing connections complete normally" needs no new check**: the ledger matches by **identity** (`is_new_client` scans `client_ctxs[]`, see [[server-client-accounting-needs-identity-removal]]), so a client already in the table has `is_new_client` false and naturally bypasses the gate.

## Why not close the listener

The literal reading of "stop accepting" is `uv_close()` on the listen handle (new connects get RST immediately). **Rejected**:

1. **The vtable has no "close listening only, keep clients" level.** The existing slots are only `listen` (open) and `disconnect` (tear everything down). Adding one would mean changing the public `uvbus_transport_vtable_t` and implementing it in five drivers; moreover TCP `disconnect` and the listen close callback share the `server->clients` free path, so closing the listener early would turn IPC's three `uv_close()` calls that lack `uv_is_closing()` guards into load-bearing code.
2. **The contract does not require unbinding the port**, it says "does not accept new connections". Stopping admission suffices and leaves connected peers untouched. The port is still released by `uvrpc_server_free()`.

## Why not call uvbus_stop() while at it

`uvbus_stop()` only sets `bus->is_active = 0`, and `uvbus_send` / `send_to` / `broadcast` all treat that as "closed". Routing stop through it would leave the server **unable to answer** — violating the second half of the very same sentence. So `uvbus_stop()` was left untouched.


## Timeline

- time: 2026-10-17T17:17:14
  kind: decision
  summary: "Created this page: uvrpc_server_stop() 关的是会话准入，不是监听器"
  source: "commit 73fd203 + tests/acceptance/refusals.c"
  affects: [server-stop-is-admission-not-unbind]

- time: 2026-10-17T17:17:35
  kind: decision
  summary: "stop 的语义定在准入层：拒绝分支而非丢弃，不关监听器，也不走 uvbus_stop"
  source: "commit 73fd203 + tests/acceptance/refusals.c"
  affects: [server-stop-is-admission-not-unbind]

- time: 2026-12-16T13:25:59
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [server-stop-is-admission-not-unbind]
