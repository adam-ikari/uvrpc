# UVRPC Examples

This directory holds UVRPC's example sources. **Only examples registered with CMake appear in `dist/bin/`** —
every section below lists what actually builds and runs today; the only exception among the 63 source files is
`rpc_user_impl.c` (deliberately has no `main`, see the "The only example without a binary" section below), everything else has a build target.

## Build and run

```bash
./scripts/setup_deps.sh          # first time: fetch and build vendored dependencies
cmake -S . -B build -DUVRPC_BUILD_EXAMPLES=ON
cmake --build build -j$(nproc)
./dist/bin/<example name>
```

All examples statically link `libuvrpc`; no extra runtime environment is needed.

## Basic RPC

| Example | Description |
| --- | --- |
| `simple_server.c` / `simple_client.c` | Smallest server and client pair, running one request-response |
| `test_oneway.c` | How to call a oneway (no response wait) method |
| `msgid_demo.c` | msgid generation and request matching |

```bash
# terminal 1
./dist/bin/simple_server
# terminal 2
./dist/bin/simple_client
```

## A complete application: KV service

`schema/kv.fbs` defines three methods `Put` / `Get` / `Delete`, `kv_server.c` implements the handlers,
and `kv_client.c` is the caller. This is organized the way a real project would be: your own schema, generated bindings, server and
client compiled separately, instead of stuffing one call into a demo.

```bash
# terminal 1
./dist/bin/kv_server                       # defaults to tcp://127.0.0.1:5555
# terminal 2
./dist/bin/kv_client
```

The client verifies in order: write, read back, missing key, delete, repeated delete, and a rejected call; **it exits non-zero if any of them mismatches**,
so it is both an example and a smoke test (`ctest -R generated_api` runs the same bindings over SAMELOOP in a single process).

Two points worth copying:

- The generated binding's `create_client()` **only starts connecting and does not wait for completion**; the connection result arrives in a callback, and a synchronous call
  returns `NOT_CONNECTED` while the connection is incomplete. The example explicitly pumps the loop to wait for the callback instead of assuming it is connected.
- The string fields returned by `*_sync()` are **copies**, and the caller is responsible for freeing them with the generated
  `uvrpc_kvservice_<Method>_response_free()`; when calling `uvrpc_client_call()` directly, the data the callback
  receives is valid only during the callback, so you must copy it yourself to keep it.

## Two services, two processes: inventory + audit

`schema/shop.fbs` puts `InventoryService` and `ShopAuditService` in one schema, yet the build
produces two separate processes: `shop_inventory_server` and `shop_audit_server`, each listening on its own port, sharing no code
with each other, only this schema.

```bash
./dist/bin/shop_inventory_server tcp://127.0.0.1:7101 &
./dist/bin/shop_audit_server    tcp://127.0.0.1:7102 &
./dist/bin/shop_client
```

`shop_client` verifies in order: stock query, successful reservation that decrements, rejected reservation, sold-out SKU, two "reserve + audit write" pairs,
and the table array returned by the audit query plus the `limit` semantics. **It exits non-zero on any mismatch**, so it is also an end-to-end smoke test.

Three points:

- **A business rejection is not an RPC error**: when stock is insufficient, `Reserve` returns `UVRPC_OK` with `ok=false`, and the remaining quantity is unchanged.
  If you encoded "no stock" as a transport error, the caller could not tell "service unreachable" from "business says no".
- **Orchestration lives in the caller**: handlers run on the server's own event loop, with the request object still alive on the dispatch stack, so a handler can neither
  block waiting on another service nor send a response after it returns. When you need cross-service composition, the caller calls
  the two services in sequence from its own loop (which is what `shop_client` does).
- **Query results are table arrays**: `HistoryResponse.items` is `[HistoryItem]`, and `*_sync()` copies element by element,
  including the strings inside each element, so the result stays readable after return; free it with
  `uvrpc_shopauditservice_History_response_free()`.

At the binding level this is guarded by `ctest -R generated_table_array`: SAMELOOP, single process, covering the three copy paths `_sync` / `_all` /
`_any` and their respective free functions.

For the end-to-end walkthrough of this example (including business rejection vs RPC error, orchestration in the caller, and the deliberately omitted service discovery/TLS)
see [Two Services, Two Processes](/guide/microservice-example) ([Chinese](/zh/guide/microservice-example)).

## Transports

Each example switches transport by changing the address to `tcp://` / `udp://` / `ipc://` / `inproc://` / `sameloop://`.

| Example | Description |
| --- | --- |
| `udp_rpc_demo.c` | UDP: connectionless, lossy |
| `sameloop_rpc_demo.c` | SAMELOOP: zero-lock fast path within one loop |
| `simple_inproc.c` | INPROC: named endpoint within one loop |
| `uvbus_demo.c` | Use the UVBus transport layer directly, bypassing the RPC layer |

## Streaming responses

| Example | Description |
| --- | --- |
| `streaming_demo.c` | The server sends several frames with `uvrpc_request_send_response_more()`, and the client detects the end with `uvrpc_response_is_stream_more()` / `..._is_stream_end()` |

## Microservice composition

| Example | Description |
| --- | --- |
| `minimal_gateway.c` | Smallest service composition: the frontend handler calls the backend, then replies to the client |

```bash
./dist/bin/minimal_gateway
# client: quad(10) call rc=0
# frontend: quad(10) forwarded -> double(10) = 20 -> reply 40
# gateway: quad(10) -> 40 (expected 40) OK
```

Two services and two clients share one loop, no threads and no locks. The point is that a handler
can start and await an RPC: `uvrpc_request_t` is a stack object of the dispatch function and cannot be stored for
an asynchronous reply, so synchronous waiting is the viable way to compose calls.

## Async and concurrency

| Example | Description |
| --- | --- |
| `async_await_demo.c` | Asynchronous callbacks |
| `async_chain_demo.c` | Chained calls |
| `concurrent_demo.c` | Multiple clients concurrently |
| `primitives_demo.c` | promise / combinators from `uvrpc_primitives.h` |

The promise combinators also have separate test targets: `test_promise_basic`, `test_promise_combinators`,
`test_promise_race_simple`, `test_promise_race_only`, `test_promise_race_debug`,
`test_primitives_simple`. Examples for the async primitives (`uvasync.h`) are `uvasync_demo`,
`uvasync_minimal_test`.

## Event loop

| Example | Description |
| --- | --- |
| `loop_injection_example.c` | Inject your own `uv_loop_t` into UVRPC, supporting multiple instances sharing or not sharing a loop |
| `test_sameloop.c` | Basic SAMELOOP round trip |
| `test_sameloop_multiclient.c` | Multiple clients on the same loop |
| `test_sameloop_recursion.c` / `test_sameloop_stress.c` | Recursive calls and stress scenarios |

> **Using INPROC / SAMELOOP requires creating a registry**: `uvbus_loop_registry_new()` returns a
> `uvbus_loop_registry_t*`, pass it to **every config that needs to talk to each other** with `uvrpc_config_set_loop_registry()`,
> and free it with `uvbus_loop_registry_free()` when done. The framework keeps no state on the loop,
> so `uv_loop_t loop = {0};` or not no longer affects these two transports. See
> [Architecture](/architecture/).

## FlatBuffers / RPC DSL

| Example | Description |
| --- | --- |
| `flatbuffers_simple_demo.c` | FlatBuffers introduction |
| `rpc_dsl_demo.c` | Type-safe RPC API generated by `tools/uvrpcc.py` |
| `gateway_demo.c` | Using UVRPC as a message gateway |
| `debug_test.c` | Debugging helper |

## Memory allocator

`allocator_demo.c` demonstrates `uvrpc_alloc()` / `uvrpc_free()`.

The allocator has only two compile-time options: `system` and `mimalloc` (the default). A third `custom`
option that once existed, along with its pluggable function-pointer table, was removed on 2026-10-01 (`687418f`) — that table was the only tolerated
exception to this repository's "zero mutable global" constraint, and when it was removed nothing called it except one self-reference.

So the boundary "flatcc frame buffers can only be freed with `free()`" **is guarded by no test at all**, only by structure:
cross-heap frees are silent here — measured on a mimalloc build, `mi_free()` on a pointer returned by `malloc()`
reports no error and exits 0, and no build configuration can observe it. Free points inside the library all go through
`uvrpc_free_encoded()` (`src/uvrpc_flatbuffers.h`, a wrapper around `free()`); look at it when changing call sites.

## UVBus (independent of the RPC layer)

| Example | Description |
| --- | --- |
| `uvbus_server_only.c` | Server only |
| `uvbus_client_only.c` | Client only |
| `uvbus_broadcast_test` / `uvbus_simple_test` / `uvbus_unit_tests` | Transport layer tests (built under `tests/`) |

## Broadcast

The RPC layer has no "publish-subscribe" API; broadcast is a transport-layer capability: `uvbus_broadcast()`
(`include/uvbus.h`). The publisher does not care how many subscribers there are, and subscribers can come and go at any time; UDP is its typical use.
For a reference implementation see `examples/scenario_4_broadcast_mode.c` (currently not in the build targets, see below).

## Scenario demos and uvbus-level examples

These 13 previously had no build targets, i.e. "nobody compiled them again after they were written". They run, but have no output description; below is
what each of them is for.

| Example | Description |
| --- | --- |
| `scenario_1_simple_request_response.c` | Scenario 1: minimal request-response |
| `scenario_2_streaming_data_transfer.c` | Scenario 2: streaming data transfer |
| `scenario_3_oneway_logging.c` | Scenario 3: oneway logging, no response wait |
| `scenario_4_broadcast_mode.c` | Scenario 4: broadcast mode |
| `scenario_5_mixed_mode_api.c` | Scenario 5: the three modes mixed |
| `stream_api_demo.c` / `simple_stream_dsl.c` | Two ways to write the streaming API |
| `test_10_requests.c` | 10 consecutive requests |
| `test_simple_server.c` | Starts only the server, paired with a separate client |
| `test_semaphore.c` / `test_semaphore2.c` | Two semaphore usages |
| `uvbus_minimal_test.c` / `uvbus_standalone_test.c` / `uvbus_working_example.c` | Using the uvbus transport layer standalone, without uvrpc |

```bash
# terminal 1
./dist/bin/scenario_1_simple_request_response
# terminal 2
./dist/bin/simple_client
```

## The only example without a binary

`rpc_user_impl.c` **deliberately has no `main`** — it is an implementation snippet you "fill in your service logic", not a runnable program.
The correct way to use it is to compile it together with the generated `_server_stub.c` into your own executable:

```bash
cc -I build/generated/rpc_api -I include my_main.c \
   build/generated/rpc_api/rpc_mathservice_server_stub.c \
   build/generated/rpc_api/rpc_mathservice_rpc_common.c \
   -o my_service dist/lib/libuvrpc.a -lpthread -lm -lrt -ldl
```

`multi_service_loop_reuse.c` and `rpc_dsl_usage_example.c` are live examples of this: each implements its own
`uvrpc_<service>_handle_request` and then links the generated stub.

Beyond that, all 63 source files under `examples/` produce a `dist/bin/` binary.

## Similar problems already fixed

Historically there were 23 of these. All are now handled; the ones worth recording:

- **13 were simply never registered**, compiled with zero errors, all that was missing was `create_example_target(...)`
- `scenario_4_broadcast_mode.c` had a stray `fflush(stdout);` line inserted into a `printf` argument list, a syntax error that never compiled
- `multi_service_loop_reuse.c`, `test_multi_services.c` drifted from the generated API: `create_server` gained a registry parameter, `create_client` gained a connect callback
- `flatbuffers_demo.c` needed the flatcc reader for `rpc_example.fbs`, which the build never generated for it
- `rpc_dsl_usage_example.c` mixed three inconsistent APIs, including `rpc_register_all()` and `MathService_Add()` — **neither of these functions exists in the generator or the templates**, they were written against features that were never implemented
- `stream_dsl_demo.c` wrote flatbuffers reads as C++ member access (`chunk->chunk_id`) and used a type `StreamRequest_t` that exists on neither side; flatcc's `as_root` returns a table pointer, and fields go through the generated accessors
- `test_retry.c` and `generated_client_example.c` were written against a long-renamed API generation: `rpc_client_create()`, the response field `resp->data`, `BenchmarkService_Add()`, and an `rpc_benchmark.fbs` that never existed. The retry feature itself **has always existed**, it just moved to the client (`uvrpc_client_set_max_retries`)

The root cause of the last two is worth remembering: the `generate_dsl` target covered only one schema, `log_service.fbs`, and the generator **did not strip comments**
— it treated the grammar-explaining `/* rpc_service ServiceName { ... } */` block in the schema as a real service, producing code that would not compile.
Both were fixed at the root: DSL generation was generalized to multiple schemas, and comments are stripped uniformly before parsing.

**Registration itself is the anti-rot measure** — every real defect the acceptance suite has dug out today had the same root cause: "no test compiles this code".

## Companion documentation

- [RPC_CALL_GUIDE.md](RPC_CALL_GUIDE.md) — how to choose between request-response / streaming / oneway
- [INPROC_README.md](INPROC_README.md) — the INPROC transport
- [LOG_SERVICE_README.md](LOG_SERVICE_README.md) — the log service example (`schema/log_service.fbs`)
- `../benchmark/` — performance benchmarks, see [Benchmark](/guide/benchmark)

## Learning path

**Beginner**: `simple_server.c` / `simple_client.c` → `test_oneway.c` → `streaming_demo.c`

**Intermediate**: `loop_injection_example.c` → `async_await_demo.c` → `concurrent_demo.c` →
`gateway_demo.c`

**Advanced**: `rpc_dsl_demo.c` → `uvbus_demo.c` → `sameloop_rpc_demo.c` → `benchmark/`

**Tuning**: `allocator_demo.c` → [Benchmark](/guide/benchmark) →
`uvrpc_client_call_batch()`

> There used to be a `perf_mode_demo.c` demonstrating a "performance mode switch". That switch was only stored and never took effect,
> and was removed together with its API; do not look for it under that name.

## FAQ

**Q: Can the examples be used in production as-is?**
No. Examples only demonstrate API usage; they lack error handling, logging, monitoring, and tests.

**Q: How do I turn one into my own service?**
Copy the closest example and replace the address, handler, and callback; inside a handler `req->params` is valid only
during the callback, so you must copy it yourself to keep it across callbacks (the IMPORTANT block in `include/uvrpc.h`).

**Q: How do I measure performance?**
Use `benchmark/`, not the example programs. The numbers only mean anything under "sequential ping-pong + logging off +
`UV_RUN_ONCE`", and UDP numbers only hold on local loopback.

## Contributing a new example

1. The example must run standalone and depend only on the public API;
2. Register it in the `create_example_target(...)` list in `CMakeLists.txt`, otherwise it will not be built;
3. Add a row to the matching category on this page;
4. Run `ctest` once to confirm there is no regression.
