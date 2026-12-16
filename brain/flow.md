---
slug: flow
title: Key flows
role: key flows
updated: "2026-12-16T11:53:48"
---

# Key flows

## End-to-end path of a typical request

The full path of an ordinary RPC (for example `"echo"` over `tcp://127.0.0.1:5555`) from entry to exit. Every step happens inside callbacks of the **same** `uv_run()` call — nothing blocks and nothing crosses threads.

```mermaid
sequenceDiagram
  participant U as User code
  participant C as uvrpc_client
  participant FB as uvrpc_flatbuffers
  participant B as uvbus (vtable)
  participant T as Transport driver tcp/udp/ipc
  participant S as uvrpc_server
  participant H as User handler

  Note over U,S: Startup (one-time)
  U->>S: uvrpc_config_new / set_loop / set_address / set_transport
  U->>S: uvrpc_server_create + uvrpc_server_register("echo", handler)
  U->>S: uvrpc_server_start() -- listen only, does not run the loop
  U->>C: uvrpc_client_create + uvrpc_client_connect()
  U->>U: uv_run(loop, UV_RUN_DEFAULT) -- the event loop belongs to the user

  Note over C,H: One call
  U->>C: uvrpc_client_call("echo", data, size, cb, ctx)
  C->>C: allocate a sequential msgid, register in the pending ring buffer (idx = msgid % N)
  C->>FB: uvrpc_encode_request(msgid, method, params)
  FB-->>C: RpcFrame bytes (type=0)
  C->>B: uvbus_client_send(bytes)
  B->>T: vtable->send()
  T-->>S: socket readable -> recv callback

  S->>T: uvbus recv callback (bytes, ctx)
  T->>S: server_on_recv
  S->>FB: uvrpc_decode_request -> msgid / method / params
  S->>S: look up the handler table by method
  S->>H: handler(req, ctx)
  H->>S: uvrpc_request_send_response(req, OK, result, size)
  S->>FB: uvrpc_encode_response(msgid, type=1, data)
  S->>B: uvbus_server_send_to(bytes, client)
  B-->>C: socket readable -> client recv callback

  C->>FB: uvrpc_decode_response -> msgid / status / result
  C->>C: validate pending[idx].msgid, take out (callback, ctx)
  C->>U: callback(resp, ctx) -- result delivered on the stack
```

Key points:

- **msgids are generated sequentially**, so callback routing takes the O(1) direct slot `msgid % N` in a ring buffer instead of a hash table (the trade-off is recorded in [[ring-buffer-over-uthash]]).
- **The frame format is minimal**: `RpcFrame { msgid:u32, type:u8, method:string, data:[ubyte] }`, where `type` distinguishes Request / Response / ResponseMore / Error (see [[minimal-rpcframe-schema]]).
- **Backpressure is the concurrency control**: when the pending ring buffer is full the call returns an error immediately and the caller backs off based on it — that is the lock-free per-client concurrency cap (see [[pending-buffer-as-concurrency-control]]).

## Other important flows

### Oneway (fire-and-forget)

`uvrpc_client_call_oneway()` only encodes and sends; it registers nothing in pending and waits for no response. The server may batch frames, flushed periodically by the **pump timer** (`uvrpc_config_set_pump_interval()`); a 0ms interval means immediate mode. Response-driven immediate mode was settled in `d42bfbf`.

### Stream (one request, many responses)

The server calls `uvrpc_response_send_stream(chunk, more)` several times inside the handler, with `more=0` on the last frame; the client tells them apart with `uvrpc_response_is_stream_more()` / `uvrpc_response_is_stream_end()`. `type=ResponseMore` allows multiple frames for the same msgid. Note: **the framework keeps no stream state** (since `75b15ca` stream management was removed from the uvrpc layer entirely); it only passes the frame flag through.

### Broadcast (publish/subscribe)

`uvbus_broadcast()` goes through the transport's `vtable->broadcast`; for UDP that is point-to-point fan-out with client registration. Codegen has separate publisher/subscriber templates (`tools/templates/broadcast_*.j2`).

### Failure / reconnect paths

- Connection failure → the status callback of `uvrpc_client_connect_with_callback()`; error codes are uniformly `uvrpc_error_t`, turned into text by `uvrpc_strerror()`.
- Timeout/retry → `uvrpc_client_set_max_retries()`, with `uvrpc_client_call_no_retry()` as the bypass.
- Connection cap → `uvrpc_config_set_max_clients()` on the server, which triggers a dedicated error code.
- **INPROC/SAMELOOP teardown order**: the reverse-order scenario of freeing the server before the client is covered by `test_transport_lifetime`, and ASan must be clean.

### Driving the loop correctly in tests (a pitfall already hit once, don't hit it again)

- Polling for a condition: use `UV_RUN_ONCE` (block until at least one event, return, then re-check the condition), **not** `UV_RUN_DEFAULT` — a live connection keeps the loop referenced and `uv_run` never returns.
- Just flushing close/connect callbacks: `UV_RUN_NOWAIT`.
- Stopping the loop from another thread: `uv_stop()` does not wake `epoll_wait`; use a `uv_async_t` to stop it on the target thread.

Evidence: `8dc1b78`, `b404542` (recorded in [[uv-run-once-benchmark-methodology]]).
