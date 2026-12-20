# UVRPC Single-Threaded Model and Loop-Injection Guarantees

## Design principles

UVRPC strictly follows these design principles:

1. **Single-threaded model**: all operations run in a single libuv event loop
2. **Zero-lock design**: no locks, mutexes, or atomic operations
3. **Zero mutable globals**: no file-scope variables rewritten by requests (except `static const` tables)
4. **Loop injection**: the user's event loop is injected through configuration

## Loop injection

### Injecting through configuration

```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);  // inject the user's event loop
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");

uvrpc_server_t* server = uvrpc_server_create(config);
```

### Struct design

Every core struct carries a loop pointer:

```c
struct uvrpc_config {
    uv_loop_t* loop;  // the event loop injected by the user
    // ...
};

struct uvrpc_server {
    uv_loop_t* loop;  // inherited from config
    // ...
};

struct uvrpc_client {
    uv_loop_t* loop;  // inherited from config
    // ...
};

struct uvrpc_transport {
    uv_loop_t* loop;  // inherited from server/client
    // ...
};
```

### Using the event loop

```c
// server
uvrpc_server_start(server);
uv_run(&loop, UV_RUN_DEFAULT);  // the user controls the event loop

// client
uvrpc_client_connect(client);
uv_run(&loop, UV_RUN_ONCE);  // handle connection events
uv_run(&loop, UV_RUN_ONCE);  // handle responses
```

## Single-threaded guarantees

### No threading code

- ✅ no pthread_create
- ✅ no std::thread
- ✅ no thread pool
- ✅ no work queue

### Lock-free design

- ✅ no pthread_mutex
- ✅ no std::mutex
- ✅ no spinlock
- ✅ no atomic operations

### No global state

- ✅ no global loop variable
- ✅ no global server/client instance
- ✅ no hidden per-loop state: the INPROC/SAMELOOP endpoint registry is **created and passed in by the caller**
  (`uvbus_loop_registry_new()` + `uvrpc_config_set_loop_registry()`);
  the framework leaves nothing on the loop. See the [architecture docs](/architecture/).

### No global variables

The whole project has **no** file-scope mutable globals. That number used to be 1: a pluggable
custom allocator function pointer table that existed only in `custom` builds and was written by
`uvrpc_allocator_init()`. It was deleted, not hidden behind conditional compilation. The reason
was not that it was unsafe ("registering an allocator is an initialization action" holds under
the single-threaded model) but that it directly conflicts with this principle, and nothing
used it, tested it, or covered it in CI.

Allocators are now a compile-time choice between two (system / mimalloc); the type is decided by
`UVRPC_DEFAULT_ALLOCATOR`, and `uvrpc_alloc/free` pick an implementation through preprocessor
branches, with no allocator state at runtime. All other file-scope state is read-only: each
transport's `static const` vtable lands in `.data.rel.ro.local` and is never rewritten after
relocation.

## Concurrency model

### Synchronous operations

All I/O is asynchronous, driven by libuv callbacks:

```c
// connect
uvrpc_client_connect(client);  // non-blocking, returns immediately
// the callback fires when the connection completes

// request
uvrpc_client_call(client, "method", data, size, callback, ctx);  // non-blocking
// the callback fires when the response arrives
```

### Event loop

All events are processed serially in the same event loop:

```c
uv_run(&loop, UV_RUN_DEFAULT);
```

libuv guarantees:
- only one callback runs at a time
- no concurrent access to shared data
- no locks needed

## What happens when resources run out: three layers of lock-free rejection

Zero threads and zero locks mean "wait when full" has no place in this model: blocking would stall the whole loop. So all three limits **fail fast and hand the decision back to the caller**, and all of them are synchronous return values:

| Trigger | Return code | Criterion |
|---|---|---|
| In-flight requests over quota | `UVRPC_ERROR_RATE_LIMITED` | `max_concurrent > 0 && current_concurrent + 1 > max_concurrent`; checked for both single and batch calls |
| Routing slot occupied | `UVRPC_ERROR_CALLBACK_LIMIT` | `pending_callbacks[msgid & (N-1)]` is already held by an active entry (a low-bit collision counts as full; it does not mean N is really reached) |
| Transport write queue full | `UVRPC_ERROR_TRANSPORT_BUSY` | `uvbus_send()` returns `UVBUS_ERROR_BUFFER_FULL` |

Two things to remember: `current_concurrent` counts requests that have **registered a callback and are waiting for the final response**; oneway requests take no slot. `uvrpc_client_call_batch()` is judged as a whole batch: if it exceeds the quota, not a single frame is sent. The server has an analogous rejection: when the connection count reaches `max_clients`, it replies with an error response frame.

## How much data one request can carry

The limit applies to the **encoded frame**, not the payload; and encoding overhead is **not constant**: measured, a 0-byte payload produces a 38-byte frame, 1 byte gives 51, 100 bytes gives 48 (due to FlatBuffers alignment). So "max payload = 65536 - 48" is only an approximation.

Measured on the current tree (2026-12-20, identical across runs), the boundary **differs** for the three socket transports:

|Transport|Max payload|
|---|---|
|TCP|65480|
|IPC|65480|
|UDP|65440|

All three enforce the same `UVBUS_DEFAULT_MAX_FRAME_SIZE`; the differing results come only from the different encoding overhead at each transport's stopping size. UDP loses the most, which fits it being a datagram protocol with its own ceiling below the frame limit.

**So the safe cross-transport limit is the lowest of the three, 65440, not TCP's 65480**: pick a payload at TCP's boundary and on UDP or IPC you will **silently get no response**.

Exceeding the limit **drops the whole frame**, it does not truncate, and there are two shapes of that. A length prefix beyond the limit (or zero) makes the transport reset its read buffer: the request is gone and the caller can only wait for its own request to time out rather than receive a short answer. Bytes arriving faster than they can be processed, so the 256 KB read buffer itself overruns (a handler that runs the loop while the peer keeps sending), are different: TCP and IPC close the connection through the normal bookkeeping, so the client is told the connection ended instead of waiting out its deadline. UDP is connectionless and only resets.

> `UVBUS_MAX_FRAME_SIZE` (1MB) is defined in `uvbus_config.h` but referenced nowhere in the library: no payload can approach it, and the effective value is the 64KB default. It looks like a limit, but it is not.

## When the response never arrives: request timeouts

All three rejection layers return **synchronously**, but one case cannot be returned synchronously: the request has already gone out and the response never comes. That is normal on lossy transports (UDP drops a response, the server never knows, and the client waits for nothing).

A slot used to be released only when the response arrived, so a dropped response **held it forever** until that client disconnected; once the quota was exhausted, the client returned `UVRPC_ERROR_RATE_LIMITED` permanently, with no link between that error and its cause. Now each pending-callback slot carries a deadline (`timeout_ms`, default `UVRPC_DEFAULT_TIMEOUT_MS` = 30 seconds):

```c
uvrpc_config_t* cfg = uvrpc_config_set_timeout(uvrpc_config_new(), 2000);
uvrpc_client_t* client = uvrpc_client_create(cfg);
/* can also be changed at runtime */
uvrpc_client_set_timeout(client, 0);   /* 0 = disabled, restores the old behavior */
```

On expiry the slot is returned and your registered callback is invoked with `UVRPC_ERROR_TIMEOUT`.

**The contract, stated precisely: notification is not later than that client's "next call", not "the moment of expiry".** There is no per-client timer in the implementation: the sweep happens before issuing a request and checking the quota, so a client that sends one request and goes idle is not interrupted. That is a deliberate trade-off: attaching a libuv timer to each client would force `uvrpc_client_free()` to go through asynchronous handle close (an application that closes the loop without pumping it gets `UV_EBUSY`), and that lifecycle semantics is harder to change back than "timely notification". For applications that keep sending requests (the ones that actually accumulate leaks), the next call does the next sweep, and the difference is invisible. When expired slots exceed the per-pass limit (32), the sweep keeps going until the table is empty: every expired request is notified, not just the first batch.

Also note: timeouts and packet loss are **indistinguishable**. No response could mean the packet was lost, the server is slow, the server crashed, or the address is wrong; from the client these four look identical. A timeout only tells you "nothing arrived", not "why".

## Multi-instance support

Because of loop injection, multiple independent instances can be created:

```c
uv_loop_t loop1, loop2;
uv_loop_init(&loop1);
uv_loop_init(&loop2);

uvrpc_config_t* config1 = uvrpc_config_new();
uvrpc_config_set_loop(config1, &loop1);

uvrpc_config_t* config2 = uvrpc_config_new();
uvrpc_config_set_loop(config2, &loop2);

uvrpc_server_t* server1 = uvrpc_server_create(config1);
uvrpc_server_t* server2 = uvrpc_server_create(config2);

// the two servers run independently, with no shared state
```

### Scaling model: no "automatic scale"

The library creates no threads and has no setting for core count, process count, or worker threads; one instance is one loop on one thread. Horizontal scaling is the application's job:

- **Threads / cores**: each thread runs its own loop and its own instances. Instances share no mutable state, and INPROC/SAMELOOP endpoints are isolated through their own registries. The `multiloop_threads` test verifies this with 4 instances × 50 round trips (the only reports under TSan come from libuv internals).
- **Processes**: each process is an independent instance, using different ports or socket paths, with clients connecting by address. There is no service discovery or load balancing; that belongs to an external service framework layer.

Several services can also run on one loop (`multi_service_loop_reuse`), but that is not parallelism, just sharing one event loop.

## Generated code

Code generated by the RPC DSL also follows the single-threaded model:

```c
// generated server_stub.c
void rpc_register_all(uvrpc_server_t* server) {
    // register only, no threads created
    uvrpc_server_register(server, "Add", rpc_handler, NULL);
}

// user implementation (rpc_user_impl.c)
int rpc_handle_request(const char* method_name, const void* request, uvrpc_request_t* req) {
    // synchronous handling, no concurrency
    // send the response using req->loop
}
```

## Advantages

1. **High performance**: no lock contention, no context switching
2. **Predictable**: serial execution, easy to debug
3. **Scalable**: multiple instances, multiple processes
4. **Cloud-native**: suits containerized deployment
5. **Unit-test friendly**: easy to mock and test

## Verification

### Checklist

- [x] every struct has a loop field
- [x] no global loop variable
- [x] no pthread / mutex / atomic calls (a full grep hits only one comment in `uvbus_transport_udp.c:350`)
- [x] no mutex calls
- [x] no atomic operations
- [x] all I/O uses libuv callbacks
- [x] generated code follows the same pattern

### Tests

```bash
# multi-instance test
./dist/bin/rpc_dsl_usage_example server tcp://127.0.0.1:5556 &
./dist/bin/rpc_dsl_usage_example server tcp://127.0.0.1:5557 &
# the two servers run independently, with no conflict
```

## Three places the library decides for you

The single-threaded model is about **data** not being shared; three behaviors affect the **whole process**. They do not violate the model, but callers should know about them.

### 1. Socket transports ignore SIGPIPE

When the server writes a response to a connection the client has closed, the kernel raises SIGPIPE, whose default action is to **terminate the process**. libuv on Linux only sets macOS's `SO_NOSIGPIPE`, so the signal is delivered as usual; libuv itself hands the same failure to the write callback as `UV_EPIPE`, which is where the caller can handle it. Client timeouts, crashes, network loss, and load balancers reaping idle connections all take this path: "a TCP RPC server that dies when a client dies" is not a server you can ship.

So creating a TCP/UDP/IPC transport does a one-time `signal(SIGPIPE, SIG_IGN)`. Applications using only INPROC or SAMELOOP are unaffected.

**The cost**: SIGPIPE is process-wide, and your application can no longer rely on it for its own sockets. If your program needs SIGPIPE's default behavior, restore it yourself **before** creating any socket transport, and accept the resulting crash risk.

### 2. Failed requests use a separate frame type

When you call a wrong method name or the server returns an error, the client gets a non-zero `status`, `result_size` of 0, and `frame_type` of `UVRPC_FRAME_TYPE_RESPONSE_ERROR`.

Why a separate frame type matters: error frames and result frames used to be the same frame, and the payload cannot prove itself: a handler may legitimately return "a 4-byte integer plus a piece of text". Without the distinction, calling a nonexistent method returned `status == UVRPC_OK` with the error message's ASCII text as the "result", which **looks nothing like an error**.

`frame_type` is now a named constant (`UVRPC_FRAME_TYPE_RESPONSE` etc.), no longer a magic number. **This is a wire-format change**: a new server with an old client still shows "success carrying error bytes"; an old server with a new client has its error frames ignored. Nothing is released yet at 0.x, so this is the cheapest moment to change it.

### 3. Freeing an object with callbacks in flight just drops a reference

`uvbus_free()` / `uvrpc_client_free()` **release** rather than free memory: the reference count drops, and only at zero is the object really destroyed. While a connection is in flight the transport holds a reference of its own, returned by the connection callback.

So after freeing you **must pump the loop** before callbacks actually finish; without pumping, the transport and client stay alive. That is also why each test drains the loop and closes its timer handles when wrapping up.

## Summary

UVRPC fully follows the single-threaded model and loop injection:

✅ Single-threaded, zero locks, zero mutable globals  
✅ Loop injection, the user controls the event loop  
✅ Asynchronous I/O, non-blocking operations  
✅ Multi-instance support, no process-level shared state between instances  

> Exception, see the previous section: socket transports ignore SIGPIPE, which is process-wide.
✅ High performance, predictable, easy to test
