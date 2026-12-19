# UVRPC Design Philosophy

## Core principles

### 1. Minimalist design

UVRPC pursues extreme simplicity; every design decision follows "less is more":

#### Single responsibility
- **Minimal API**: only essential functions, each doing one thing
- **Zero redundancy**: no duplicate or alternative functionality
- **Clear interfaces**: every function's parameters and return values are unambiguous

#### One programming model
- **Consistent naming**: the `uvrpc_module_action` pattern, intuitive and readable
- **Uniform error handling**: all functions return error codes in the same style
- **Uniform callback pattern**: all asynchronous operations use the same callback signature

#### An intuitive workflow
**Server (code-generation mode)**:
```c
// 1. Create the config
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

// 2. Create the server (generated server code, including handler registration)
Calculator_server_t* server = Calculator_server_create(config);

// 3. Start and run
Calculator_server_start(server);
uv_run(&loop, UV_RUN_DEFAULT);
```

**Server (generic mode, good for loop reuse)**:
```c
// 1. Create the config
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

// 2. Create the server (generic API, several services can share a loop)
uvrpc_server_t* server = uvrpc_server_create(config);

// 3. Register handlers
uvrpc_server_register(server, "Calculator.Add", calculator_add_handler, NULL);
uvrpc_server_register(server, "Calculator.Subtract", calculator_subtract_handler, NULL);

// 4. Start and run
uvrpc_server_start(server);
uv_run(&loop, UV_RUN_DEFAULT);
```

**Handler auto-generation**:
```flatbuffers
// Declare the service in the FlatBuffers schema
namespace Example;

table AddRequest {
  a: int;
  b: int;
}

table AddResponse {
  result: int;
}

rpc_service Calculator {
  Add(AddRequest): AddResponse;
}
```

```c
// Generated code (nothing to write by hand)
Calculator_Add(client, request, response_callback, ctx);
```

**Client (code-generation mode)**:
```c
// 1. Create the config
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

// 2. Create the client (generated client code)
Calculator_client_t* client = Calculator_client_create(config);

// 3. Call RPC (generated type-safe function)
Calculator_Add(client, request, response_callback, ctx);

// 4. Run the event loop
uv_run(&loop, UV_RUN_DEFAULT);
```

**Client (generic mode, good for loop reuse)**:
```c
// 1. Create the config
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

// 2. Create the client (generic API, several services can share a loop)
uvrpc_client_t* client = uvrpc_client_create(config);

// 3. Connect and call
uvrpc_client_connect(client);
uvrpc_client_call(client, "Calculator.Add", params, size, callback, NULL);

// 4. Run the event loop
uv_run(&loop, UV_RUN_DEFAULT);
```

#### Low learning cost
- **Single header**: include `uvrpc.h` and every feature is available
- **Code generation**: declare services in the FlatBuffers DSL and get a type-safe API
- **Generated handlers**: server handlers and client call code are generated, nothing to write by hand
- **Type safety**: generated code provides compile-time type checking, avoiding runtime errors

### 2. Zero threads, zero locks, zero mutable globals

UVRPC is built on the libuv event loop; all I/O runs asynchronously on a single thread:

- **Zero threads**: no extra threads are created, everything happens in the event loop
- **Zero locks**: the single-threaded model needs no locking
- **Zero file-scope mutable globals**: all state is passed through contexts, enabling multiple instances

#### Mutable-globals policy

The precise claim is "zero **mutable** globals", not "zero globals". The distinction: compile-time constants, function pointer tables, and read-only metadata are fine; file-scope variables rewritten by requests are not.

**At the user level**:
- **Multiple instances**: one process can create several independent UVRPC instances
- **Flexible event loops**: instances can run in separate loops or share one loop
- **Single-threaded, no contention**: each instance runs in its own event loop; the framework creates no threads, so no mutable state is shared
- **One thing you must do**: INPROC/SAMELOOP require you to create an endpoint registry and pass it to every config that must see each other (see below). TCP/UDP/IPC do not

**At the implementation level**:
- **INPROC/SAMELOOP transports**: the endpoint table lives in a **registry created and passed in by the caller**, so it is neither process-global nor occupying a field of the loop
- **Memory allocator**: a compile-time choice between two (system / mimalloc), with **no allocator state at all**. There used to be a pluggable custom allocator that needed a global function pointer table, conflicting with this principle; nothing used it, tested it, or covered it in CI, so it was deleted rather than hidden behind conditional compilation
- **The vtable is constant**: the five transports' `static const uvbus_transport_vtable_t` land in `.data.rel.ro.local` and are read-only at runtime
- **Design rule**: prefer "attach state to the object that should own it" (`loop`, `client`, `server`); consider a global only when there is nowhere else to put it

**How INPROC/SAMELOOP actually does it**:

Server and client are created from two separate configs; the only thing they must share is the endpoint table. So the **caller** creates that table and passes it to every config that must see each other, which gives **zero mutable globals + zero locks**, while the framework leaves nothing on the user's loop:

```c
/* src/uvbus_loop_registry.h -- the real implementation */
typedef struct uvbus_loop_registry {
    uint32_t magic;          /* identifies whether this pointer is ours */
    int      refcount;       /* retain on listen/connect, release on free */
    void*    inproc_endpoints;   /* 256-bucket hash table */
    void*    sameloop_servers;   /* singly linked list */
} uvbus_loop_registry_t;

uvbus_loop_registry_t* reg = uvbus_loop_registry_new();
uvrpc_config_set_loop_registry(server_config, reg);
uvrpc_config_set_loop_registry(client_config, reg);
```

**Why this API**: the registry used to hang off `loop->data`, libuv's only per-loop user field.
But deciding "is this pointer ours" requires **dereferencing** it, and libuv 1.47's `uv_loop_init()`
deliberately preserves that field, so `uv_loop_t loop; uv_loop_init(&loop);` (the pattern libuv's
own docs show) leaves stack garbage there: measured, it crashed about one time in five. Once the
caller passes the registry in, nothing the caller does to its own loop can touch it.
See the [architecture docs](/architecture/).

Two registries cannot see each other, which is exactly the old "partitioned by loop" semantics,
now expressed explicitly by the caller:

```c
/* Two unrelated endpoint sets: one registry each */
uvbus_loop_registry_t* reg_a = uvbus_loop_registry_new();
uvbus_loop_registry_t* reg_b = uvbus_loop_registry_new();

uvrpc_config_set_loop_registry(config_a, reg_a);
uvrpc_config_set_loop_registry(config_b, reg_b);
```

This has a semantic consequence: **`inproc://name` is scoped to a single loop, not the whole process**.
The same endpoint name on another loop will not be found.

### 3. Performance-driven

- **Zero-copy**: FlatBuffers serialization with direct data access; INPROC/SAMELOOP pass pointers
- **Efficient allocation**: mimalloc is the default allocator
- **Batch submission**: `uvrpc_client_call_batch()` sends N frames in one call (note: the automatic
  batching + timed flush path is currently just fields, see the [single-threaded model](/guide/single-thread-model))
- **Event-driven**: non-blocking I/O, reject when full instead of waiting

### 4. Transparency first

- **Public structs**: every struct definition is public and directly accessible
- **No hidden magic**: no internal state or hidden logic
- **Full control**: the user fully controls object lifetimes

### 5. Loop injection and loop reuse

Supports a custom libuv event loop for flexible multi-instance deployment:

#### Loop injection pattern
```c
uv_loop_t custom_loop;
uv_loop_init(&custom_loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &custom_loop);

uvrpc_server_t* server = uvrpc_server_create(config);
uvrpc_server_start(server);

uv_run(&custom_loop, UV_RUN_DEFAULT);
```

#### Loop reuse strategy

**Improvements from code-generation mode**:
- Each service generates its own function prefix (e.g. `uvrpc_MathService_create_server`)
- Different services can share one loop without signature clashes
- Multiple services can be registered dynamically on one loop
- Suits multi-service setups and loop reuse

**Advantages of the generic API mode**:
- Uses the generic `uvrpc_server_t` and `uvrpc_client_t` types
- Several services can share one loop
- Handlers can be registered and unregistered dynamically
- Suits multi-service setups needing fine control

**Loop reuse example (code-generation mode)**:
```c
/* Several services sharing one loop */
uv_loop_t loop;
uv_loop_init(&loop);

/* Service 1: Calculator */
uvrpc_server_t* math_server = uvrpc_mathservice_create_server(&loop, "tcp://127.0.0.1:5555");
uvrpc_mathservice_start_server(math_server);

/* Service 2: Echo */
uvrpc_server_t* echo_server = uvrpc_echoservice_create_server(&loop, "tcp://127.0.0.1:5556");
uvrpc_echoservice_start_server(echo_server);

/* Service 3: User */
uvrpc_server_t* user_server = uvrpc_userservice_create_server(&loop, "tcp://127.0.0.1:5557");
uvrpc_userservice_start_server(user_server);

/* All services run in the same loop */
uv_run(&loop, UV_RUN_DEFAULT);

/* Cleanup */
uvrpc_mathservice_free_server(math_server);
uvrpc_echoservice_free_server(echo_server);
uvrpc_userservice_free_server(user_server);
```

**Loop reuse example (generic API mode)**:
```c
/* Several services sharing one loop */
uv_loop_t loop;
uv_loop_init(&loop);

/* Service 1: Calculator */
uvrpc_config_t* config1 = uvrpc_config_new();
uvrpc_config_set_loop(config1, &loop);
uvrpc_config_set_address(config1, "tcp://127.0.0.1:5555");
uvrpc_server_t* server1 = uvrpc_server_create(config1);
uvrpc_server_register(server1, "Calculator.Add", calc_add_handler, NULL);
uvrpc_server_register(server1, "Calculator.Subtract", calc_subtract_handler, NULL);
uvrpc_server_start(server1);

/* Service 2: Echo */
uvrpc_config_t* config2 = uvrpc_config_new();
uvrpc_config_set_loop(config2, &loop);
uvrpc_config_set_address(config2, "tcp://127.0.0.1:5556");
uvrpc_server_t* server2 = uvrpc_server_create(config2);
uvrpc_server_register(server2, "Echo.EchoString", echo_handler, NULL);
uvrpc_server_start(server2);

/* All services run in the same loop */
uv_run(&loop, UV_RUN_DEFAULT);
```

**Advantages**:
- **Multiple instances**: several independent UVRPC instances per process
- **Flexible deployment**: run separately or share an event loop
- **Unit-test friendly**: each test can use its own event loop
- **Cloud-native**: suits containerized deployment and microservices
- **Resource efficiency**: services share a loop, cutting thread-creation overhead

### 6. Unified asynchrony

Every operation is asynchronous:

- Server: requests handled through callbacks
- Client: responses received through callbacks
- Connection: established asynchronously, reported through a callback

### 7. Multi-protocol support with a unified abstraction

Multiple transport protocols behind one abstract interface, used identically:

```c
/* TCP transport */
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

/* UDP transport */
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_address(config, "udp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_UDP);

/* IPC transport */
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_address(config, "ipc:///tmp/uvrpc.sock");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_IPC);

/* INPROC transport */
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_address(config, "inproc://my_service");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_INPROC);
```

**Identical call style**:
- Every transport uses the same API calls
- Server: `uvrpc_server_create()`, `uvrpc_server_start()`
- Client: `uvrpc_client_create()`, `uvrpc_client_connect()`, `Calculator_Add()` (generated)
- Callback pattern: connect callback, receive callback, response callback
- **Change only the URL**: switching transports means changing the address prefix

**What code generation gives you**:
- **No hand-written handler registration**: server handler code is generated
- **No hand-written client calls**: type-safe client call functions are generated
- **Compile-time type checking**: parameter and return types are checked automatically
- **Less boilerplate**: serialization/deserialization code is generated

## Minimalist design in practice

### Two usage modes

UVRPC offers two usage modes for different needs:

**Mode 1: code generation (fast development)**
- Server: `<Service>_server_create()` generates the complete server code
- Client: `<Service>_client_create()` generates the complete client code
- Strengths: fast development, type safety, less boilerplate
- Fits: single-service projects, quick prototyping

**Mode 2: generic API (flexible reuse)**
- Server: `uvrpc_server_create()` + `uvrpc_server_register()` to register handlers manually
- Client: `uvrpc_client_create()` + `uvrpc_client_call()` with the method name given manually
- Strengths: loop reuse, sharing across services, flexible control
- Fits: multi-service projects, loop reuse, fine-grained control

### Minimal API

**Generic API (about 10 functions)**:
- `uvrpc_config_new()`, `uvrpc_config_free()`
- `uvrpc_config_set_loop()`, `uvrpc_config_set_address()`
- `uvrpc_config_set_transport()`
- `uvrpc_server_create()`, `uvrpc_server_start()`, `uvrpc_server_free()`
- `uvrpc_server_register()`
- `uvrpc_client_create()`, `uvrpc_client_connect()`, `uvrpc_client_free()`
- `uvrpc_client_call()`

**Generated API (auto-generated)**:
- Per service: `<Service>_server_create()`, `<Service>_server_start()`, `<Service>_client_create()`
- Type-safe call functions: `<Service>_<Method>()`
- No manual handler registration or method names

### Minimal data structures

Every data structure holds only the fields it needs:

```c
// Config struct (include/uvrpc.h:215-223, real fields)
struct uvrpc_config {
    uv_loop_t* loop;
    char* address;
    uvbus_transport_type_t transport;   // the UVBus enum itself, no second-level type
    int max_concurrent;
    int max_pending_callbacks;
    uint32_t msgid_offset;
    int max_clients;
};

// Request struct (include/uvrpc.h:231-239, real fields)
struct uvrpc_request {
    uvrpc_server_t* server;
    uint32_t msgid;
    char* method;             // valid only during the callback
    uint8_t* params;          // valid only during the callback
    size_t params_size;
    void* client_ctx;         // for replying: uvbus_send_to(..., client_ctx)
    void* user_data;
};
```

The `transport` field is `uvbus_transport_type_t` directly: the RPC layer and the transport layer **share one enum**, with no `uvrpc_transport_type` / `uvrpc_comm_type_t` intermediate type and no mapping function. Whether it is a server or a client is decided by which object you create (`uvrpc_server_create` vs `uvrpc_client_create`), not by a field.

### Minimal dependencies

UVRPC has only 3 runtime dependencies:

1. **libuv**: event loop (required)
2. **FlatCC**: FlatBuffers encoding/decoding (required, and must be built from source: no distro package exists)
3. **mimalloc**: default allocator (switchable with `-DUVRPC_ALLOCATOR_DEFAULT=system`)

**uthash** is a build-time header dependency used in one place: the server's `method name → handler` table (`src/uvrpc_server.c`). It is not a counterexample to "the project avoids hash tables": in-flight callback routing on the client was deliberately changed to direct array indexing, for the reasons in the [single-threaded model](/guide/single-thread-model). (The gateway ID map that also used it was removed: it had no consumer inside the library and was not part of the exported API in `include/`.)

**GoogleTest** is needed only with `-DUVRPC_BUILD_TESTS=ON`, not by library users.

### Minimal build

```bash
# Dependencies must be built first (libuv/flatcc/mimalloc/uthash/gtest come from submodules)
git clone https://github.com/adam-ikari/uvrpc.git && cd uvrpc
./scripts/setup_deps.sh
./build.sh release

# or use CMake directly
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

`./build.sh` accepts `[clean|debug|release|system|mimalloc]`; artifacts always land in `dist/lib/libuvrpc.a` and `dist/bin/`. Skipping `setup_deps.sh` fails right at `cmake/Dependencies.cmake` with the reason spelled out.

### Minimal configuration

No complex config files: everything is configured in code:

```c
// No config file, no environment variables
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
```

## Architecture

### Layered architecture

```mermaid
graph TB
    subgraph Layer3["Layer 3: Application"]
        A1[service handlers]
        A2[client callbacks]
        A3[user logic]
    end

    subgraph Layer2["Layer 2: RPC layer"]
        B1[uvrpc_server_t]
        B2[uvrpc_client_t]
        B3[uvrpc_context_t]
    end

    subgraph Layer1["Layer 1: UVBus transport layer"]
        C1[uvbus_t<br/>unified handle]
        C1v[uvbus_transport_vtable_t<br/>7 slots]
        C2[uvbus_transport_tcp.c]
        C3[uvbus_transport_udp.c]
        C4[uvbus_transport_ipc.c]
        C5[uvbus_transport_inproc.c]
        C7[uvbus_transport_sameloop.c]
    end

    subgraph Layer0["Layer 0: dependencies"]
        D1[libuv]
        D2[FlatCC]
        D3[mimalloc]
    end

    A3 --> B1
    A3 --> B2
    B1 --> C1
    B2 --> C1
    B1 --> D2
    B2 --> D2
    C1 --> C1v
    C1v --> C2
    C1v --> C3
    C1v --> C4
    C1v --> C5
    C1v --> C7
    C2 --> D1
    C3 --> D1
    C4 --> D1
    C5 --> D1
    C7 --> D1
    B1 --> D3
    B2 --> D3

    style Layer3 fill:#e1f5ff
    style Layer2 fill:#fff4e6
    style Layer1 fill:#f0f0f0
    style Layer0 fill:#f9f9f9
```

### Unified transport abstraction

**Transport interface (`include/uvbus.h:129-137`, real definition)**:

```c
typedef struct uvbus_transport_vtable {
    int  (*listen)(void* impl, const char* address);
    int  (*connect)(void* impl, const char* address);
    void (*disconnect)(void* impl);
    int  (*send)(void* impl, const uint8_t* data, size_t size);
    int  (*send_to)(void* impl, const uint8_t* data, size_t size, void* target);
    int  (*broadcast)(void* impl, const uint8_t* data, size_t size);
    void (*free)(void* impl);
} uvbus_transport_vtable_t;
```

Three key points:

- **7 slots, callbacks are not among them**. Callbacks live on `uvbus_config` and are copied into the transport object once at creation; the vtable describes "what this transport can do", not "who receives the result".
- **Every slot's first parameter is `void* impl`**. Transport-specific state (`uv_tcp_t` / `uv_pipe_t` / socket / sameloop server entry) hides inside the impl struct, and the bus layer sees only a pointer. Adding a transport therefore touches neither the bus, the RPC layer, nor any call site.
- **No optional slots like `set_timeout`**. The transport layer needs no timeout capability flag, and the bus config has no timeout fields either (there used to be `timeout_ms` / `enable_timeout`, read by nobody, now deleted). Timeout is caller semantics: `uvrpc_async_*` takes an explicit argument and starts its own `uv_timer`.

The vtable itself is `static const`, assigned once at instance creation; measured, it lands in `.data.rel.ro.local` (read-only data under PIE), which is allowed by "zero mutable globals".

**One way to use it**:
```c
/* The API calls are identical no matter which transport is used */

/* 1. Create the config */
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);

/* 2. Set the transport type and address (the only difference) */
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);    // or UDP/IPC/INPROC
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");   // or udp:// /ipc:// /inproc://

/* 3. Create the server/client (identical) */
uvrpc_server_t* server = uvrpc_server_create(config);
uvrpc_client_t* client = uvrpc_client_create(config);

/* 4. Register handlers / connect (identical) */
uvrpc_server_register(server, "method", handler, NULL);
uvrpc_client_connect(client);

/* 5. Call RPC (identical) */
uvrpc_client_call(client, "method", params, size, callback, NULL);
```

**Switching transports**:
```c
/* Change only these two lines; the rest of the code stays the same */

/* TCP to UDP */
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_UDP);
uvrpc_config_set_address(config, "udp://127.0.0.1:5555");

/* UDP to INPROC */
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_INPROC);
uvrpc_config_set_address(config, "inproc://my_service");
```

#### Occam's razor: a repeated invariant gets one home

The five transports implement one vtable, but **things with the same meaning should not be written once per driver just because they belong to different drivers**. The test is not "the code looks alike" but "whose invariant is this":

- **Cross-transport invariants → hoist to the common layer, written once.** The clearest case is the wire format: TCP / IPC / UDP all put a 4-byte big-endian length before the frame, then the payload verbatim. This used to be 9 copies of a shift plus `memcpy` (one each in send / send_to / broadcast of every socket driver); now it is generated by `uvbus_frame_write()` in `src/uvbus_frame.h`. Likewise, the check that a payload is readable sits once at each of the three entry points in `uvbus.c`, not once per slot across 15 slots in 5 drivers. The gain is not just fewer lines: **a new transport inherits the common guards automatically**, whereas copies scattered across drivers get missed again with each new transport (see the six "fixed it right in only one transport" episodes in the project memory page `sibling-transports-must-be-diffed`).
- **Transport-specific invariants → stay in each driver.** The target check in `send_to` cannot be merged: on four transports `target` is a client handle, on UDP it is a `sockaddr`, and INPROC adds an `is_active` layer, so the criteria differ. Cramming them into one common function only weakens the criteria.

"Occam" here is an actionable cut check: **when a format rule appears a second time, ask which layer it belongs to**. If it belongs to the cross-transport layer, cut it down to one copy; if it belongs to one transport's state machine, keep it. Do not merge things with different semantics just to shrink the line count: that trades correctness for surface simplicity.

The boundary of common helpers must stay tight too: `uvbus_frame_write()` writes bytes only, it allocates nothing. Allocation failure must be reported through each slot's own error code; that is transport-specific semantics and cannot be hidden inside the helper.

Negative controls are how this principle gets accepted: deliberately break the common implementation (say, shift the prefix's top byte one bit off), and a test must go red (`boundary_values` caught the version field). Otherwise this "single source of truth" has no guardian.

### Data flow

#### Request-response flow

```
client                              server
  │                                   │
  │  1. uvrpc_client_call()           │
  │     ↓                              │
  │  2. encode_request()              │
  │     ↓                              │
  │  3. transport_send()              │
  │──────────────────────────────────>│
  │                                   │ 4. transport_recv()
  │                                   │    ↓
  │                                   │ 5. decode_request()
  │                                   │    ↓
  │                                   │ 6. handler()
  │                                   │    ↓
  │                                   │ 7. encode_response()
  │                                   │    ↓
  │<──────────────────────────────────│ 8. transport_send()
  │  9. transport_recv()              │
  │     ↓                              │
  │ 10. decode_response()             │
  │     ↓                              │
  │ 11. callback()                     │
  │                                   │
```

### INPROC and SAMELOOP transport architecture

#### Goals

There are two in-process transports, differing in whether they leave the stack:

- **INPROC**: same process, same loop family, endpoints found by name, data pointers passed directly (zero-copy).
- **SAMELOOP**: requires server and client on the **same `uv_loop_t` instance**, hands off through `uv_async`, has the lowest latency, and short-circuits the vtable.

Neither needs **a network stack, locks, or process globals**.

#### Architecture

```mermaid
graph TB
    subgraph L["same uv_loop_t"]
        R[uvbus_loop_registry_t<br/>created by the caller<br/>magic + refcount]
        subgraph SV["uvrpc_server_t → uvbus_t"]
            S1[uvbus_transport_inproc.c<br/>inproc_vtable: static const]
            E[inproc_endpoint_t<br/>name / server_transport / clients[]]
        end
        subgraph CL["uvrpc_client_t → uvbus_t"]
            C1[client transport<br/>inproc_client_t]
        end
        R --> E
        S1 --> E
        C1 -->|lookup by name| E
    end
    style R fill:#fff4e6
    style E fill:#e1f5ff
```

**The registry is not global**: the caller creates it and passes it to the configs (`src/uvbus_loop_registry.h`):
magic `0x55524300` (`'URC\0'`) + refcount + two container heads. So `inproc://name` is scoped to a **single registry**, not the whole process; the same endpoint name on two registries is invisible to each other.

#### Endpoint management

**Endpoint struct** (`src/uvbus_transport_inproc.c:13-24`, real fields):

```c
typedef struct inproc_endpoint {
    char* name;
    void* server_transport;
    void** clients;
    int client_count;
    int client_capacity;
    struct inproc_endpoint* next;      /* linked list within the same bucket */
    uvbus_recv_callback_t recv_cb;
    uvbus_error_callback_t error_cb;
    void* callback_ctx;
} inproc_endpoint_t;
```

**Endpoint lookup**: inside the per-loop registry is a **256-bucket hash table** (`UVBUS_INPROC_HASH_SIZE =
UVBUS_HASH_TABLE_SIZE = 256`, djb2 hash) with a singly linked list per bucket. Every operation takes an explicit
`uvbus_loop_registry_t*`:

```c
static inproc_endpoint_t* inproc_find_endpoint(uvbus_loop_registry_t* reg, const char* name);
static void                inproc_add_endpoint(uvbus_loop_registry_t* reg, inproc_endpoint_t* endpoint);
static void                inproc_remove_endpoint(uvbus_loop_registry_t* reg, inproc_endpoint_t* endpoint);
```

**There is no `g_endpoint_list`, and no reader-writer lock.** The early docs' description of "INPROC protected by a global list + mutex" matches the implementation before `4fe8b67`; it neither holds nor reflects the design intent now: locking would directly violate zero locks, and a process global would directly violate zero mutable globals. On the SAMELOOP side it really is one singly linked list (`reg->sameloop_servers`, O(number of services) lookup), because it targets "a few services within one loop".

#### Communication flow

**Server listen** (`src/uvbus_transport_inproc.c:173-230`):

```c
inproc_listen(impl, "inproc://test_endpoint")
  ├─ reg = uvbus_loop_registry_retain(transport->registry)  // the registry passed via config
  │    └─ no registry passed → returns NULL → listen fails (the error names the creation method)
  ├─ inproc_buckets_ensure(reg)                          // lazily allocate the 256 buckets
  ├─ name = address + strlen("inproc://")
  ├─ inproc_find_endpoint(reg, name)  → if it exists, return UVBUS_ERROR_ALREADY_EXISTS
  └─ inproc_add_endpoint(reg, endpoint)
```

**Client connect** (`:252+`): `retain(loop)` → `inproc_find_endpoint(reg, name)` →
`inproc_add_client(endpoint, client)` (the client array doubles its capacity as needed). A missing endpoint is a failure; nothing is created implicitly.

**Send** (`:376-407`) is a **synchronous direct call**, with no copy and no queueing:

```c
/* client → server */
endpoint->recv_cb(data, size, client /* i.e. client_ctx */, server_ctx);
/* server → client: inproc_send_to_all() walks endpoint->clients[] calling each */
```

Three implications:
1. `data` is **the sender's buffer** and may be invalid once the callback returns: this is the root of the "valid only during the callback" constraint.
2. The call stack is `send() → peer recv_cb → peer may send() again`. Deep nesting grows the stack; SAMELOOP hands off through `uv_async` precisely to break this recursion (`src/uvbus_transport_sameloop.c:10`).
3. `client_ctx` is just `inproc_client_t*`; the server uses it to tell connections apart, the same convention as `uvbus_send_to(..., client_ctx)` on the TCP side.

#### Memory management

**Endpoint lifetime**:
- Created in `listen()`, added to its loop's registry
- Removed on server `disconnect` / `free`
- The bucket array is freed when the refcount hits zero; the caller frees its own reference with `uvbus_loop_registry_free()`

**Client list**: small initial capacity, removed on disconnect via `inproc_remove_client`, capacity doubles as needed (`src/uvbus_transport_inproc.c:103-115`).

**Callback copying**: on connect, callbacks are copied from the transport object into `inproc_client_t`, so freeing the transport layer cannot lead to access through a dangling pointer.

#### Performance characteristics

**Zero-copy**: data pointers are passed directly; no serialization overhead (RPC frames are already encoded one layer up).

**Low latency**: no network stack, no syscalls, no context switches, but be clear that it is a **synchronous callback**, not "as asynchronous as the network". Use SAMELOOP when you need asynchronous handoff.

**Limits on throughput**:
- Lock-free and copy-free, but the server does **no** batching: one `send` is one walk of callbacks.
- `client_ctxs` is deduplicated by linear scan at the RPC layer (`src/uvrpc_server.c:70-76`); with many short connections that O(n) lands on the receive hot path.
- SAMELOOP has a fixed `SAMELOOP_MAX_CLIENTS = 64` per server, with no growth.

#### Usage example

```c
// server
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "inproc://my_endpoint");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_INPROC);

uvrpc_server_t* server = uvrpc_server_create(config);
uvrpc_server_register(server, "add", add_handler, NULL);
uvrpc_server_start(server);

uv_run(&loop, UV_RUN_DEFAULT);

// client (same process)
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "inproc://my_endpoint");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_INPROC);

uvrpc_client_t* client = uvrpc_client_create(config);
uvrpc_client_connect(client);

uvrpc_client_call(client, "add", params, size, callback, NULL);

uv_run(&loop, UV_RUN_DEFAULT);
```

## Memory management

### Allocator support

UVRPC supports two memory allocators, both chosen at compile time:

1. **mimalloc** (default): high-performance allocator
2. **system**: standard malloc/free

There is no third. The old pluggable custom allocator needed a file-scope function pointer table,
conflicting with the first principle, "zero mutable globals"; beyond one self-reference nothing
called it, so the whole `custom` path was deleted along with the table (`687418f`). The deletion
missed something in its accounting: symbol search cannot see the CI `custom-allocator` job or the
cross-heap free regression test, which were real consumers of that capability.
Switching allocators at runtime would also mean threading a context through every allocation call,
a trade-off this repository does not make.

### Allocation strategy

- **Zero-copy**: FlatBuffers data is accessed directly, no copying
- **Bulk allocation**: fewer allocation calls
- **Prompt release**: freed as soon as the callback completes

## Error handling

### Error codes

```c
#define UVRPC_OK 0
#define UVRPC_ERROR -1
#define UVRPC_ERROR_INVALID_PARAM -2
#define UVRPC_ERROR_NO_MEMORY -3
#define UVRPC_ERROR_NOT_CONNECTED -4
#define UVRPC_ERROR_TIMEOUT -5
#define UVRPC_ERROR_TRANSPORT -6
```

### Error handling pattern

```c
int ret = uvrpc_client_connect(client);
if (ret != UVRPC_OK) {
    // handle the error
    fprintf(stderr, "Connection failed: %d\n", ret);
}
```

## Performance

### Zero-copy

- FlatBuffers data accessed directly
- No unnecessary memory copies
- Data passed by pointer

### Event loop

- Single-threaded event loop
- Non-blocking I/O
- Batching is explicit via `uvrpc_client_call_batch()`; there is no automatic batching

### Allocation

- mimalloc allocator
- Less memory fragmentation
- Faster allocation

### No performance mode switch

There used to be `uvrpc_config_set_performance_mode(config, UVRPC_PERF_LOW_LATENCY |
UVRPC_PERF_HIGH_THROUGHPUT)`. Its value was stored in the config, copied into the client, used to
derive `batching_enabled`, and then **read by no code at all**: automatic batching, batch flush, and
timed flushing were never wired up, and `pool_size` / `timeout_ms` / `pump_interval` were in the same
class. On 2026-09-29 these write-only fields and their setters were deleted (criteria and history in
project memory `pending-buffer-as-concurrency-control`).

Today there are exactly three things the client can tune: `max_concurrent` (in-flight request quota,
checked for single and batch calls), `max_pending_callbacks` (callback routing table capacity, must be
a power of 2), and `max_clients` (server connection quota). To "send N frames at once", call
`uvrpc_client_call_batch()` explicitly: it is real, but still registers a callback slot per frame.

**Performance numbers**: this section gives no per-mode ops/s. Real throughput depends on transport,
message size, and host; measure it with `benchmark/perf_benchmark.c` on your own machine (see
[Benchmark](/guide/benchmark)). Throughput numbers without the host and configuration stated do not
go into the docs.

#### Callback routing array

Client response routing uses a fixed-size pointer array, `idx = msgid & (max_pending_callbacks - 1)`
(`src/uvrpc_client.c:250`):

- **O(1) lookup**: bitwise AND instead of modulo, direct array access, no hashing
- **Configurable**: at runtime, `uvrpc_config_set_max_pending_callbacks(config, n)`. `n` must be a
  power of 2 within `[64, UVRPC_MAX_PENDING_CALLBACKS]` (`1<<22`); otherwise it **silently falls
  back** to `UVRPC_DEFAULT_PENDING_CALLBACKS` (`1<<10`, 1,024 slots) with no error (`src/uvrpc_config.c:90-101`)
- **Memory cost**: the array itself is one pointer per slot, about 8 KB for the default 1,024 slots
  (the old default of 65,536 slots was about 512 KB; measured on the same machine, peak RSS went
  from 3,184 to 2,676 KiB with no latency difference); each in-flight request also allocates a
  `pending_callback_t`, `sizeof` 40 bytes on 64-bit (`msgid`, callback, ctx, the slot's release
  hook and its deadline). The entry used to carry a 152-byte `uv_timer_t` and never-read fields
  such as `generation` / `method` / `is_polling`, all deleted on 2026-09-29

The cost you should know: two msgids with the same low bits collide in one slot, and a new call is
rejected outright when the slot is occupied (`UVRPC_ERROR_CALLBACK_LIMIT`). So "the array is full"
does not mean in-flight requests really hit the capacity limit; a collision counts as full. Full
analysis in project memory `ring-buffer-over-uthash`.

```c
// Correct usage: must be a power of 2
uvrpc_config_set_max_pending_callbacks(config, 1 << 10);  // default, 1,024 slots
uvrpc_config_set_max_pending_callbacks(config, 1 << 20);  // high concurrency, max 1 << 22
```

#### Alignment of nested payloads

The business payload is a complete FlatBuffers buffer packed into the frame's `[ubyte]` vector. The
handler reads int64/double values straight out of it, so the payload pointer must be 8-byte aligned in
the **final buffer**. Two things together guarantee that:

1. `create_payload_vec()` aligns the vector data to 8 (`src/uvrpc_flatbuffers.c`);
2. `start_frame()` starts the frame with `flatcc_builder_start_buffer(..., block_align=8)`. The
   generated `start_as_root()` uses block_align=0, which lets the 4-byte root offset push the vector
   to a 4-mod-8 offset, making int64/double reads unaligned: silent on x86, reported by UBSan.

All three frame encoders (request / response / response-more) must go through `start_frame()`.
Re-check this invariant when adding an encoder or changing the frame format.
`tests/acceptance/frame_payload_alignment.c` asserts alignment for three encoders × 40 payload
lengths, and `udp_payload_alignment.c` checks that the frame start delivered by the transport is
likewise 8-aligned.

## Extensibility

### Custom transports

Implement `uvbus_transport_vtable_t` (7 function pointers, `include/uvbus.h:129-137`) and hook it into
a branch of `create_transport()` (`src/uvbus.c:134`) to add a custom transport protocol.

### Custom serialization

Modify `uvrpc_flatbuffers.c` to support other serialization formats.

The allocator is not an extension point: it has exactly two compile-time values, `system` / `mimalloc`,
with no interface to implement.

> **Note**: custom transports and serialization are advanced features; use them only when truly needed.
> In most applications the defaults (TCP/UDP/IPC/INPROC transports, FlatBuffers serialization, mimalloc
> allocator) are enough.

## Best practices

### Server

1. Inject a custom event loop with `uvrpc_config_set_loop()`
2. Handle requests quickly in `uv_handler`; avoid blocking
3. Send responses asynchronously with `uvrpc_request_send_response()`

### Client

1. Call asynchronously with `uvrpc_client_call()`
2. Handle responses in the callback
3. Disconnect with `uvrpc_client_disconnect()`

### Memory management

1. Free requests with `uvrpc_request_free()`
2. Free responses with `uvrpc_response_free()`
3. Free objects with `uvrpc_server_free()` and `uvrpc_client_free()`

### INPROC

1. Suits module-to-module communication inside one process
2. Best performance, lowest latency
3. No network stack, no serialization
4. Suits high-frequency call scenarios

## Summary

UVRPC's design philosophy emphasizes:

- **Minimalism**: minimal API, dependencies, and configuration
- **Simplicity**: one programming model, an intuitive workflow
- **Performance**: zero-copy, efficient allocation, event-driven
- **Flexibility**: loop injection, multiple protocols, custom extensions
- **Reliability**: error handling, resource management, async guarantees
- **Zero mutable globals**: no file-scope variables rewritten by requests, enabling multiple instances
- **Type safety**: the FlatBuffers DSL generates a type-safe API with handlers and call code
- **Unified abstraction**: one interface for many protocols, switch transports by changing the URL
- **Flexible deployment**: instances run separately or share an event loop
- **Code generation**: server handlers and client call code are generated, nothing hand-written

These principles make UVRPC a high-performance, easy-to-use, flexible RPC framework for a wide range of applications.

INPROC/SAMELOOP are the only two transports that need state shared across connections; careful design ensures:
- user code is unaffected
- no threads are created, no locks added, no file-scope mutable globals
- INPROC/SAMELOOP shared state lives in the registry created and passed in by the caller (the framework never touches the user's loop)
- multiple instances can run concurrently
- optimal performance