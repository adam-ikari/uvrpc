---
slug: architecture
title: System architecture
role: system architecture
updated: "2026-12-16T11:52:47"
---

# System architecture

## Overview

A layered structure with strictly one-directional dependencies, top to bottom. **The RPC semantics layer never touches transport details, and the transport layer does not understand RPC frames** — that boundary is the entire reason `uvbus` exists as its own layer.

| Layer | Responsibility | Key code |
|---|---|---|
| Application layer | User handlers, response callbacks, callers of generated code | `examples/`, `generated/` (generated at build time, never edit by hand) |
| RPC semantics layer `uvrpc_*` | config / server / client / context / msgid / idmap / FlatBuffers encode-decode / error codes / retry | `src/uvrpc_*.c`, `include/uvrpc.h` |
| Async primitives layer | Promise, Semaphore, WaitGroup, the `all/race/allSettled` combinators; the `uvasync` scheduler and semaphore-based throttling | `src/uvrpc_primitives.c`, `src/uvasync.c`, `include/uvrpc_primitives.h`, `include/uvasync.h` |
| Transport abstraction layer **UVBus** | `uvbus_t` + vtable: `listen / connect / send / send_to / broadcast / disconnect / free`; pure byte transport | `src/uvbus.c`, `include/uvbus.h`, `include/uvbus_config.h` |
| Transport implementations | Five peer drivers sharing one vtable contract | `src/uvbus_transport_{tcp,udp,ipc,inproc,sameloop}.c` |
| Foundation | Event loop, serialization, allocator | vendored git submodules under `deps/`: libuv, flatcc, mimalloc, uthash, gtest |

Two more pieces cut across the layers: **codegen** (`tools/uvrpcc.py` + `tools/templates/*.j2`, generating stub/client/broadcast code from `schema/*.fbs`) and the **frame format** (a single `RpcFrame` in `schema/rpc.fbs`, see [[minimal-rpcframe-schema]]).

## Module graph

```mermaid
graph TD
  subgraph APP["Application layer"]
    EX[examples / generated-code callers]
  end

  subgraph RPC["RPC semantics layer uvrpc_*"]
    CFG[uvrpc_config]
    SRV[uvrpc_server]
    CLI[uvrpc_client]
    FB[uvrpc_flatbuffers encode/decode]
    ID[uvrpc_idmap / msgid]
    CTX[uvrpc_context]
  end

  subgraph ASYNC["Async primitives layer"]
    PRIM[uvrpc_primitives<br/>Promise / Semaphore / WaitGroup]
    UVAS[uvasync<br/>scheduler + throttling]
  end

  subgraph BUS["Transport abstraction layer UVBus"]
    UVBUS["uvbus_t + vtable"]
    T1[tcp]
    T2[udp]
    T3[ipc]
    T4[inproc]
    T5[sameloop]
    REG["uvbus_loop_registry<br/>created by the caller and passed in"]
  end

  subgraph DEPS["Foundation deps/"]
    LIBUV[libuv event loop]
    FLATCC[FlatCC / FlatBuffers]
    MIM[mimalloc or system]
    UT[uthash]
  end

  EX --> CFG
  EX --> SRV
  EX --> CLI
  EX --> PRIM
  CFG --> SRV
  CFG --> CLI
  SRV --> UVBUS
  CLI --> UVBUS
  CLI --> FB
  SRV --> FB
  CLI --> ID
  SRV --> CTX
  CLI --> UVAS
  UVAS --> PRIM
  UVBUS --> T1 & T2 & T3 & T4 & T5
  T4 --> REG
  T5 --> REG
  T1 & T2 & T3 --> LIBUV
  FB --> FLATCC
  SRV --> MIM
  CLI --> UT
```

**Responsibility boundary** (`docs/architecture/`): UVBus only moves bytes and never touches the RPC protocol or serialization; uvrpc only handles msgid matching, method routing, and callback lifetime, and does not know which kind of socket sits underneath. Adding a transport changes only the uvbus layer; adding RPC semantics changes only the uvrpc layer.

## Constraints

Hard constraints that must be cleared before any change:

1. **Loop injection**: the library **never** calls `uv_run` / `uv_stop` / `uv_loop_close`; it only accepts the `uv_loop_t*` injected via `uvrpc_config_set_loop()`.
2. **The caller creates the registry**: the INPROC / SAMELOOP endpoint table is created by the caller via `uvbus_loop_registry_new()` and passed to every config that needs to discover the others; the framework never reads or writes `uv_loop_t::data`. A transport retains it once each in `listen()` / `connect()` and releases it in `free()`; the caller calls `uvbus_loop_registry_free()` after the transports are freed. The older scheme that hung the registry on `loop->data` was reversed: the magic guard had to dereference a user pointer, libuv 1.47 preserves that field, and a non-zero-initialized loop segfaulted in about 20% of measured runs. Details in [[loop-data-registry-over-global-hash]]. TCP/UDP/IPC need no registry.
3. **C99 only**: `CMAKE_C_STANDARD 99`; source code must not use `_Static_assert` / `_Generic` / `_Atomic` / `<stdatomic.h>` (tests may use C++/GTest).
4. **Zero mutable file-scope globals**: `src/` must have 0 under system/mimalloc builds (the single exception, `g_custom_allocator`, is compiled out by `#if`). Allocator dispatch is a **compile-time** `#if UVRPC_DEFAULT_ALLOCATOR`, not a runtime switch.
5. **Zero locks, zero atomics**: under the single-threaded model, no `pthread_mutex` / rwlock / spinlock / `UVRPC_ATOMIC_*` (those macros were removed in `ecff4de`, reverting to plain `++/--`).
6. **Warning gate**: `src/` builds with zero warnings under `-Wall -Wextra -Wpedantic`; CI treats warnings as failures.
7. **Ring buffer sizes must be powers of two**; error codes are always returned through `uvrpc_error_t` and can be turned into text with `uvrpc_strerror()`; nothing may be swallowed silently.
8. **INPROC / SAMELOOP are same-loop only**: server and client must share the same `uv_loop_t*` and discover each other by name through the caller-created registry passed in.
