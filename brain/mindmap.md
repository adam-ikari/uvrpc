---
slug: mindmap
title: Feature mindmap
role: feature mindmap
updated: "2026-12-16T11:54:59"
---

# Feature mindmap

## Feature mindmap

```mermaid
mindmap
  root((UVRPC))
    Transport UVBus
      5 transports
        TCP tcp://
        UDP udp://
        IPC ipc://
        INPROC inproc://
        SAMELOOP sameloop://
      Unified vtable
        listen connect send
        send_to broadcast
        Refcounted async cleanup
      Changing protocol only changes the address prefix
    RPC semantics uvrpc_
      Request/response Normal
      Oneway fire-and-forget
        pump timer batch flush
        Immediate mode 0ms
      Stream one request many responses
        No framework-level stream state
      Broadcast pub/sub
        UDP client-registered fan-out
      msgid + pending ring buffer
      Retry timeout connection cap
      uvrpc_context_t user context injection
    Async primitives
      Promise Future
      Semaphore
      WaitGroup
      Combinators all race allSettled
      uvasync scheduler and throttling
    Code generation uvrpcc
      Parses rpc_service syntax
      Jinja2 templates 8 sets
      Bundled FlatCC
      PyInstaller single-file distribution
      RPC mode + Broadcast mode
    Serialization and frames
      Single RpcFrame
      FlatCC zero-copy
      type distinguishes Req/Resp/More/Error
    Memory and allocation
      mimalloc by default
      system / custom optional
      Compile-time dispatch via #if
      Zero file-scope globals
    Quality and performance
      107 ctest
      ASan UAF/leaks
      warning-gate
      cppcheck static analysis
      perf_benchmark 5 transports
      direct_call baseline
    Build and engineering
      CMake C99 only
      vendored git submodules
      Output dist/bin dist/lib
      Static linking by default
      GitHub Actions three workflows
    Documentation
      VitePress site EN + Chinese
      Doxygen API
      Design philosophy and single-thread model
```

> Note: this is a feature overview inferred from the actual layout of `src/`, `include/`, `tools/`, `tests/`, and `.github/`, not a list of planned features.
