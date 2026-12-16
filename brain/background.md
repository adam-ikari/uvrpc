---
slug: background
title: Project background
role: project background
updated: "2026-12-16T11:50:46"
---

# Project background

## Why

The C ecosystem lacks an RPC framework that **fits libuv's single-threaded event loop naturally**. The project's early candidate transport/serialization stacks all came with their own threading model, which conflicted with the goal of "all I/O running serially inside one event loop": the stack was swapped three times over its history — nanomsg → ZeroMQ + msgpack → NNG + msgpack → finally settled on **libuv-native transport + FlatCC (FlatBuffers)** (lineage and rationale in [[uvrpc-tech-stack-lineage]]).

The problems it actually solves:

- Low-latency, small-payload request/response for **call semantics**, not bulk data movement
- Multiple services in one process **sharing one event loop** (loop reuse) without symbol collisions
- In-process module-to-module communication that should not pay network-stack or serialization costs (INPROC / SAMELOOP)
- A swappable transport protocol with an unchanged API — changing protocol only changes the address prefix

## Goals

- **Zero threads / zero locks / zero global variables**: library code creates no threads, adds no mutex/spinlock/atomic, and leaves no mutable file-scope globals (verified as 0 symbols by `nm` in system/mimalloc builds). This iron rule is recorded on its own in [[zero-threads-locks-globals]].
- **Unified transport abstraction**: TCP / UDP / IPC / INPROC / SAMELOOP share one API; upper layers don't notice the difference.
- **Type-safe codegen**: generate server stubs and client call functions from FlatBuffers `rpc_service` declarations, eliminating hand-written registration and string method names.
- **Measurable performance**: the sequential ping-pong numbers from `benchmark/perf_benchmark` are the single reference (SAMELOOP/INPROC ≈ 4.1 µs RTT; methodology in [[uv-run-once-benchmark-methodology]]).
- **Production-grade quality gate**: 107/107 ctest passing, ASan clean (including the server-freed-before-client UAF scenario), zero warnings under `-Wall -Wextra -Wpedantic`, enforced by CI.

## Non-goals

- **Not a bulk-data transport.** Large payloads belong on object storage, streaming pipes, or shared memory (`docs/guide/index.md` draws that boundary explicitly).
- **No multi-threaded concurrency model.** No thread pools, worker threads, or background workers; concurrency is scaled with multiple instances / processes, not threads.
- **No cross-language runtime.** Currently targets C99 callers only; there are no bindings for other languages.
- **Does not manage the `uv_loop_t` lifecycle.** Loop injection: creating the loop, `uv_run`, `uv_stop`, and `uv_loop_close` are all the user's responsibility; the library only accepts the injected loop pointer.
- **No gateway-layer capabilities.** TLS, authentication, encryption, replay protection, and service discovery are handled by an external gateway or sidecar; uvrpc is a low-level RPC + transport library, not an out-of-the-box service framework. See [[tls-auth-deferred]].

## Target user

- C developers writing **single-threaded, event-driven** services with libuv who need low-latency, small-message calls between services.
- In-process modular architectures that need **multiple services sharing one event loop** (generated code uses per-service prefixes, which supports loop reuse naturally).
- Teams with hard requirements on performance numbers and memory safety — CI runs ASan + cppcheck + warning-gate + performance regression.

> **Low confidence / to be confirmed**: the quantified success criteria under Goals and the Target user section were inferred from the README, `docs/guide/*`, and `git log`, not confirmed with the user; the "no cross-language" non-goal is also an inference (`pyproject.toml` exists, but only packages the Python-side codegen tool). The gateway-layer non-goal has been explicitly confirmed by the user, see [[tls-auth-deferred]].
