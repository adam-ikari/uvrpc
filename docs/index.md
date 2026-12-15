---
layout: home

title: UVRPC — Ultra-Fast C99 RPC Framework
titleTemplate: false

hero:
  name: UVRPC
  text: Ultra-Fast C99 RPC Framework
  tagline: Zero threads. Zero locks. Zero mutable globals. In-process round-trips in tens of microseconds.
  actions:
    - theme: brand
      text: Quick Start
      link: /quick-start
    - theme: alt
      text: GitHub
      link: https://github.com/adam-ikari/uvrpc

features:
  - title: 🚀 Ultra-Fast
    details: Built on the libuv event loop and FlatBuffers. In-process transports complete a sequential round trip in tens of microseconds; the Benchmark workflow publishes measured numbers together with the hardware they were taken on.
    link: /guide/benchmark
  - title: 🎯 Minimal by Design
    details: Zero threads, zero locks, zero file-scope globals in library code. All I/O is driven by a single libuv event loop — lock-free by construction.
    link: /guide/design-philosophy
  - title: 🔌 Five Transports, One API
    details: TCP, UDP, IPC, INPROC, and SAMELOOP — switch transports by changing the address prefix. Identical server/client API everywhere.
    link: /guide/api-guide
  - title: 📦 Zero-Copy
    details: FlatBuffers binary serialization with no intermediate copies. In-process transports pass pointers directly for minimum overhead.
  - title: 🔄 Loop Injection
    details: Bring your own uv_loop_t. Run multiple independent instances, or share a loop for zero-overhead same-loop calls.
  - title: 📚 Type-Safe Codegen
    details: Declare services with the FlatBuffers DSL; generate type-safe C client/server stubs with compile-time checking.
    link: /api/generated-api

---

::: tip What UVRPC is for
UVRPC is a **call-semantics** RPC framework — low-latency, small-payload request/response.
It is not a big-data transport; use object storage, streaming pipelines, or shared
memory for bulk data. In-process transports are already zero-copy pointer-passing,
optimal for small payloads.
:::

## What UVRPC is — and what it is not

**It is** a small C RPC + transport library for one libuv loop:

- request/response, oneway and streaming calls; FlatBuffers or raw payloads
- five transports behind one API (TCP, UDP, IPC, INPROC, SAMELOOP)
- loop injection: many independent instances, in one process or many
- optional mutual TLS over TCP (`-DUVRPC_ENABLE_TLS=ON`, see [TLS](/guide/tls))
- no threads, no locks, no mutable file-scope globals

**It is not** a service framework:

- **No service discovery, load balancing or cross-service retries.** Put a
  gateway or sidecar in front if you need them.
- **No automatic scale-out.** One instance is one loop on one thread. Scale by
  starting more instances (processes, or one loop per thread) and routing
  between them yourself.
- **No authorization, replay protection or certificate management.** Even with
  TLS, a peer is only authenticated by the certificate it presents.
- **UDP is unreliable and tested on loopback only.** It is loss-tolerant by
  design, not reliable, and there is no congestion control.
- **Not a bulk-data pipe.** Frames are capped (64 KB by default on TCP/IPC,
  64 KB on UDP). Use shared memory or a streaming store for large data.
- **TLS is opt-in and TCP-only**, and it is mutual TLS only: no one-way mode.
- **Linux is what CI verifies** (Ubuntu). The API is 0.1.x and may change.

## Quick Start

```bash
git clone https://github.com/adam-ikari/uvrpc.git
cd uvrpc
./scripts/setup_deps.sh          # build vendored libuv/flatcc/mimalloc/gtest
./build.sh                        # Release + mimalloc (default allocator)

# Run a TCP echo round-trip
./dist/bin/simple_server &
./dist/bin/simple_client
```

### Server

```c
#include "uvrpc.h"

void echo_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
    uvrpc_request_free(req);
}

int main(void) {
    uv_loop_t loop = {0};
    uv_loop_init(&loop);

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, "tcp://127.0.0.1:5555");
    uvrpc_config_set_transport(cfg, UVBUS_TRANSPORT_TCP);

    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_server_register(server, "echo", echo_handler, NULL);
    uvrpc_server_start(server);

    uv_run(&loop, UV_RUN_DEFAULT);
    uvrpc_server_free(server);
    uvrpc_config_free(cfg);
    uv_loop_close(&loop);
    return 0;
}
```

### Client

```c
#include "uvrpc.h"

static void on_response(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    /* resp->result / resp->result_size hold the reply */
    uvrpc_response_free(resp);
}

int main(void) {
    uv_loop_t loop = {0};
    uv_loop_init(&loop);

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, "tcp://127.0.0.1:5555");
    uvrpc_config_set_transport(cfg, UVBUS_TRANSPORT_TCP);

    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_client_connect(client);

    uint8_t msg[] = "hello";
    uvrpc_client_call(client, "echo", msg, sizeof(msg), on_response, NULL);

    uv_run(&loop, UV_RUN_DEFAULT);
    uvrpc_client_free(client);
    uvrpc_config_free(cfg);
    uv_loop_close(&loop);
    return 0;
}
```

## Performance

Sequential ping-pong (one request in flight), 8-byte payload, Release build,
single thread, measured by the [`Benchmark` workflow](https://github.com/adam-ikari/uvrpc/actions/workflows/benchmark.yml)
on a GitHub Actions runner. Absolute numbers vary widely by host — see
[Benchmark](/guide/benchmark) for methodology.

| Transport | Round-trip latency | Throughput (1/latency) | Use case |
|-----------|-------------------|------------------------|----------|
| SAMELOOP  | fastest | Same-loop, vtable bypass |
| INPROC    | fastest | In-process zero-copy |
| IPC       | ~1.5x slower | Local inter-process (Unix socket) |
| UDP       | slowest | Loss-tolerant; loopback only |
| TCP       | slowest | Reliable network RPC |

> Latency figures depend on the machine as much as on the library: two
> GitHub Actions runners of the same image differed by 2.2x on identical code.
> So no fixed number is published here. The Benchmark workflow records the CPU,
> memory, kernel and load of the host it measures on alongside the median of
> five 100k-request runs -- read a number together with its host, or treat it as
> unverified. Reproduce with `./dist/bin/perf_benchmark [requests] [transport]`.

**gRPC comparison.** On one 5800H host, UVRPC's loopback TCP call path measured
24.68 µs against gRPC's synchronous unary 73.74 µs, with peak RSS 2,676 KiB vs
11,684 KiB. Testing UVRPC with gRPC's own blocking call style
(`uvrpc_client_call_async`) gave 25.53 µs / 2,972 KiB — the advantage does not
come from the callback pump. The `Benchmark` workflow runs the same three-way
comparison on every push as informational data (not a gate). Its
transport gate uses within-family ratios (INPROC/SAMELOOP, IPC/TCP, UDP/TCP);
cross-family ratios track the runner hardware and are not gated. Host,
raw samples, gate rationale and build steps are in the [gRPC comparison section](/guide/benchmark#uvrpc-vs-grpc).

::: warning Throughput definition
"Throughput" above is the reciprocal of sequential round-trip latency (one
request in flight), **not** pipelined throughput. Reproduce with
`./dist/bin/perf_benchmark [requests] [transport]`.
:::

## Design Philosophy

- **Zero threads** — all I/O is managed by the libuv event loop. No thread pools, no background workers.
- **Zero locks** — the single-threaded model makes mutexes, spinlocks, and atomics unnecessary.
- **Zero mutable globals** — library code has no file-scope mutable globals (system/mimalloc builds); all state lives in context objects.

[Read the full design philosophy →](/guide/design-philosophy)

## Transports

| Transport | Address | When to use |
|-----------|---------|-------------|
| TCP       | `tcp://host:port` | Reliable network RPC |
| UDP       | `udp://host:port` | High-throughput, loss-tolerant |
| IPC       | `ipc:///path`     | Local inter-process |
| INPROC    | `inproc://name`   | In-process zero-copy; needs a registry |
| SAMELOOP  | `sameloop://name` | Same loop, vtable bypass; needs a registry |

Switching transports is a one-line change — only the address prefix differs.

## Dependencies

- **libuv** (≥ 1.0) — event loop
- **FlatCC** — FlatBuffers compiler/runtime
- **uthash** — hash tables
- **mimalloc** (optional) — high-performance allocator
- **GoogleTest** (tests only)

## Next Steps

- [Quick Start](/quick-start) — 5-minute tutorial
- [Build & Install](/build-install) — full build instructions
- [API Guide](/guide/api-guide) — complete API documentation
- [Benchmark](/guide/benchmark) — methodology and numbers
- [Single Thread Model](/guide/single-thread-model) — why no locks

UVRPC is MIT-licensed. [Star it on GitHub →](https://github.com/adam-ikari/uvrpc)
