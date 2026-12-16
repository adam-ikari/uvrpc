# UVBus and UVRPC Architecture Design

## Design principles

### UVRPC core philosophy
- Minimalist design: minimal API, each function does one thing
- Zero threads: all I/O runs asynchronously in the event loop
- Zero locks: single-threaded model, no locking needed
- Zero file-scope mutable globals: all state passed through contexts (INPROC/SAMELOOP use a per-loop registry)
- **Loop injection**: the loop's lifetime is not managed here; the user controls it completely

### UVBus role
- **Low-level transport abstraction**: a pure byte transport layer
- **No business logic**: it does not deal with the RPC protocol, serialization, etc.
- **Minimal interface**: connect, send, recv, disconnect
- **User-managed loop**: it takes a loop from the user and does not manage its lifetime

## Architecture layers

```mermaid
graph TD
    A[UVRPC<br/>RPC framework] --> A1[request/response management]
    A --> A2[serialization/deserialization<br/>FlatBuffers]
    A --> A3[method routing]
    A --> A4[callback management]

    A -->|byte stream| B[UVBus<br/>transport layer]
    B --> B1[TCP/UDP/IPC/INPROC/SAMELOOP abstraction]
    B --> B2[connection management]
    B --> B3[byte send/receive]
    B --> B4[error handling]

    B -->|network transport| C[libuv<br/>event loop]
    C --> C1[async I/O]
    C --> C2[event-driven]

    style A fill:#e1f5ff
    style B fill:#fff4e6
    style C fill:#f0f0f0
```

## Loop injection design

### Core principles

UVBus follows a **loop injection** pattern, fully in line with UVRPC's design philosophy:

1. **Never creates a loop**: UVBus creates no event loop
2. **Never starts a loop**: UVBus never calls `uv_run()`
3. **Never stops a loop**: UVBus never calls `uv_stop()`
4. **Never frees a loop**: UVBus never calls `uv_loop_close()` or `uv_loop_delete()`

### User responsibility

The user fully controls the loop's lifetime:

```c
/* 1. The user creates and initializes the loop */
uv_loop_t loop;
uv_loop_init(&loop);

/* 2. The user creates a UVBus instance (injecting the loop) -- parameters go through config, callbacks too */
uvbus_config_t* cfg = uvbus_config_new();
uvbus_config_set_loop(cfg, &loop);
uvbus_config_set_transport(cfg, UVBUS_TRANSPORT_TCP);
uvbus_config_set_address(cfg, "tcp://127.0.0.1:5555");
uvbus_config_set_recv_callback(cfg, on_recv, &server_ctx);
uvbus_t* server = uvbus_server_new(cfg);
uvbus_config_free(cfg);
uvbus_listen(server);

/* 3. The user starts the loop */
uv_run(&loop, UV_RUN_DEFAULT);

/* 4. The user stops the loop (optional) */
uv_stop(&loop);

/* 5. The user cleans up the loop */
uv_loop_close(&loop);
```

### Multiple instances

A loop can be shared by several instances:

```c
/* Scenario: several servers + one client sharing one loop */
uv_loop_t loop;
uv_loop_init(&loop);

uvbus_config_t* c1 = uvbus_config_new();
uvbus_config_set_loop(c1, &loop);
uvbus_config_set_transport(c1, UVBUS_TRANSPORT_TCP);
uvbus_config_set_address(c1, "tcp://127.0.0.1:5555");
uvbus_t* server1 = uvbus_server_new(c1);

uvbus_config_t* c2 = uvbus_config_new();           /* one config per instance */
uvbus_config_set_loop(c2, &loop);
uvbus_config_set_transport(c2, UVBUS_TRANSPORT_TCP);
uvbus_config_set_address(c2, "tcp://127.0.0.1:5556");
uvbus_t* server2 = uvbus_server_new(c2);

uvbus_config_t* cc = uvbus_config_new();
uvbus_config_set_loop(cc, &loop);
uvbus_config_set_transport(cc, UVBUS_TRANSPORT_TCP);
uvbus_config_set_address(cc, "tcp://127.0.0.1:5557");
uvbus_t* client = uvbus_client_new(cc);

uvbus_listen(server1);
uvbus_listen(server2);
uvbus_connect(client);

/* all instances share the same loop */
uv_run(&loop, UV_RUN_DEFAULT);
```

### INPROC/SAMELOOP: the caller creates the registry

INPROC and SAMELOOP store no state on the loop. Server and client are created from two separate configs and find each other through a registry **created by the caller**:

```c
uvbus_loop_registry_t* reg = uvbus_loop_registry_new();

uvrpc_config_set_loop_registry(server_config, reg);
uvrpc_config_set_loop_registry(client_config, reg);

...                                   /* create server / client, run the loop */

uvrpc_client_free(client);
uvrpc_server_free(server);
uvbus_loop_registry_free(reg);
```

It must be passed to **every config that must see each other**, otherwise they belong to different registries and cannot see each other.

TCP/UDP/IPC need no registry; one passed in is ignored. When INPROC/SAMELOOP lacks a registry, transport creation fails outright: the framework has no hidden per-loop or process-level state to fall back on, so two unrelated endpoints cannot "accidentally" connect.

**Why not `loop->data`**: that is libuv's only per-loop user field, and the framework used to occupy it. The cost was that deciding "is this pointer ours" required **dereferencing** it; and libuv 1.47's `uv_loop_init()` deliberately preserves that field (stores and writes it back, `deps/libuv/src/unix/loop.c:30-38`), so `uv_loop_t loop; uv_loop_init(&loop);`, the pattern libuv's own docs demonstrate, left stack garbage there. Measured, about **one time in five** it segfaulted while reading the magic instead of returning an error. Once the caller passes it in, nothing the caller does to its own loop can touch it, and that whole class of problem disappears.

The cost is two extra lines for the caller, who must also manage the lifetime: each transport retains the registry, so freeing it early does not immediately cause use-after-free, but its bucket array is freed with it; still, free your reference after the transports. `tests/loop_registry_test.c` locks these behaviors down.

### Advantages

1. **Flexibility**: the user fully controls what the loop does
2. **Testability**: easy unit and integration testing
3. **Reusability**: one loop can be shared by several instances
4. **Cloud-native**: supports containerization and microservices
5. **Resource control**: the user decides when a loop is created/destroyed
6. **No races**: the user controls which thread the loop belongs to

### Caveats

1. **Loop lifetime**: keep the loop valid while UVBus is in use
2. **Thread safety**: the loop must run on the thread that created it
3. **Resource cleanup**: free UVBus instances first, then clean up the loop
4. **Error handling**: check that the loop is initialized

### Correct ordering

```c
/* Correct order: every parameter (including callbacks) goes into config first and is read once at creation */
uv_loop_t loop;
uv_loop_init(&loop);                          /* 1. init the loop */
uvbus_config_t* cfg = uvbus_config_new();
uvbus_config_set_loop(cfg, &loop);
uvbus_config_set_transport(cfg, UVBUS_TRANSPORT_INPROC);
uvbus_config_set_address(cfg, "inproc://svc");
uvbus_config_set_recv_callback(cfg, on_recv, NULL);
uvbus_t* bus = uvbus_server_new(cfg);         /* 2. create the instance */
uvbus_listen(bus);                            /* 3. start listening */
uv_run(&loop, UV_RUN_DEFAULT);                /* 4. run the loop */
uvbus_free(bus);                              /* 5. free the instance */
uv_loop_close(&loop);                         /* 6. clean up the loop */
```

## UVBus interface

### Core concepts

```c
/* UVBus handle (server and client are the same type) */
typedef struct uvbus uvbus_t;

/* Transport type -- five peers, see create_transport() in src/uvbus.c:134 */
typedef enum {
    UVBUS_TRANSPORT_TCP     = 0,
    UVBUS_TRANSPORT_UDP     = 1,
    UVBUS_TRANSPORT_IPC     = 2,   /* Unix domain socket */
    UVBUS_TRANSPORT_INPROC  = 3,
    UVBUS_TRANSPORT_SAMELOOP = 4   /* requires server/client on the same uv_loop_t instance */
} uvbus_transport_type_t;

/* Callback types (include/uvbus.h:91-121) */
typedef void (*uvbus_recv_callback_t)(const uint8_t* data, size_t size,
                                      void* client_ctx, void* server_ctx);
typedef void (*uvbus_connect_callback_t)(uvbus_error_t status, void* ctx);
typedef void (*uvbus_close_callback_t)(void* ctx);
typedef void (*uvbus_error_callback_t)(uvbus_error_t error_code,
                                       const char* error_msg, void* ctx);
```

Note the signature of `uvbus_recv_callback_t`: on the server side, receiving **also** gives you `client_ctx` (which connection it came from) alongside `server_ctx`. On the client side only the `server_ctx` slot is used (the transport decides its meaning). The three-argument version `(data, size, ctx)` found in early docs does not exist.

### Config object: the only place callbacks are attached

UVBus has **no** instance-level setters like `uvbus_server_set_recv_callback()`. Callbacks live on `uvbus_config_t` (`include/uvbus.h:212-252`) and are copied into the bus and its transport objects by `uvbus_server_new()` / `uvbus_client_new()`:

```c
uvbus_config_t* uvbus_config_new(void);
void uvbus_config_free(uvbus_config_t* config);
void uvbus_config_set_loop(uvbus_config_t* c, uv_loop_t* loop);
void uvbus_config_set_transport(uvbus_config_t* c, uvbus_transport_type_t t);
void uvbus_config_set_address(uvbus_config_t* c, const char* address);
void uvbus_config_set_recv_callback(uvbus_config_t* c, uvbus_recv_callback_t cb, void* ctx);
void uvbus_config_set_connect_callback(uvbus_config_t* c, uvbus_connect_callback_t cb, void* ctx);
void uvbus_config_set_close_callback(uvbus_config_t* c, uvbus_close_callback_t cb, void* ctx);
void uvbus_config_set_error_callback(uvbus_config_t* c, uvbus_error_callback_t cb, void* ctx);
```

The fields of `uvbus_config` are in `include/uvbus.h:140-152`: `loop`, `transport`, `address`, the four callbacks, `recv_ctx` (for `recv_cb`) and `callback_ctx` (for `connect_cb`/`close_cb`/`error_cb`). **The two ctxs are separate**: do not mix the receive context with the lifecycle context. The bus layer has no timeout settings either: `timeout_ms` / `enable_timeout` once existed in the struct but were read by nobody, and were deleted along with the other write-only fields.

### Server API

```c
uvbus_t*      uvbus_server_new(uvbus_config_t* config);  /* include/uvbus.h:279 */
uvbus_error_t uvbus_listen(uvbus_t* bus);                /* :284 */
void          uvbus_stop(uvbus_t* bus);                  /* :289 */
uvbus_error_t uvbus_send(uvbus_t* bus, const uint8_t* data, size_t size);        /* :294 -- broadcast to all connected clients */
uvbus_error_t uvbus_send_to(uvbus_t* bus, const uint8_t* data, size_t size, void* client); /* :299 */
uvbus_error_t uvbus_broadcast(uvbus_t* bus, const uint8_t* data, size_t size);   /* :313 */
```

`uvbus_server_new()` takes a **config pointer**, not `(loop, transport, address)`. The caller may still call `uvbus_config_free()`: the values have been copied out, and `address` is deep-copied (`src/uvbus.c`). Stopping and freeing are two steps: `uvbus_stop()` disconnects sessions, `uvbus_free()` returns the object.

### Client API

```c
uvbus_t*      uvbus_client_new(uvbus_config_t* config);   /* include/uvbus.h:372 */
uvbus_error_t uvbus_connect(uvbus_t* bus);                /* :325 */
uvbus_error_t uvbus_connect_with_callback(uvbus_t* bus,
                    uvbus_connect_callback_t cb, void* ctx); /* :330 -- overrides connect_cb from config */
void          uvbus_disconnect(uvbus_t* bus);             /* :335 */
uvbus_error_t uvbus_client_send(uvbus_t* bus, const uint8_t* data, size_t size); /* :340 */
```

### Accessors and freeing, common to both sides

```c
uv_loop_t*             uvbus_get_loop(uvbus_t* bus);            /* include/uvbus.h:405 */
uvbus_transport_type_t uvbus_get_transport_type(uvbus_t* bus);  /* :358 */
const char*            uvbus_get_address(uvbus_t* bus);         /* :363 */
int                    uvbus_is_connected(uvbus_t* bus);        /* :368 */
int                    uvbus_is_server(uvbus_t* bus);           /* :373 */
void                   uvbus_free(uvbus_t* bus);                /* :384 -- one free function for server/client */
```

Server and client share one `uvbus_t` type and one set of send/accessor functions; they differ only in `uvbus_server_new` + `uvbus_listen` versus `uvbus_client_new` + `uvbus_connect`. That is exactly why there is a single transport vtable: five transport drivers implement the same 7-slot contract (`include/uvbus.h:129-137`), and the bus layer only sees `void* impl`.

## How UVRPC uses UVBus

UVRPC is a UVBus consumer: the RPC layer only encodes/decodes and routes frames, **all byte I/O goes through `uvbus_send()`**. Changing transports therefore never touches the RPC layer. Below is the real wiring (internal functions, not public API).

### Server side

```c
/* src/uvrpc_server.c:59 -- the real signature has 4 parameters, client_ctx identifies the source connection */
static void server_recv_callback(const uint8_t* data, size_t size,
                                 void* client_ctx, void* server_ctx) {
    uvrpc_server_t* server = (uvrpc_server_t*)server_ctx;
    /* decode the RpcFrame, find the handler by method, build uvrpc_request_t and call it */
}

/* src/uvrpc_server.c:273-300 -- creation flow: everything through uvbus_config_* */
uvbus_config_t* bus_config = uvbus_config_new();
uvbus_config_set_loop(bus_config, config->loop);
uvbus_config_set_transport(bus_config, config->transport);
uvbus_config_set_address(bus_config, server->address);
uvbus_config_set_recv_callback(bus_config, server_recv_callback, server);
server->uvbus = uvbus_server_new(bus_config);
uvbus_config_free(bus_config);      /* values copied out; address is a uvrpc_strdup copy */
```

A handler has the type `typedef void (*uvrpc_handler_t)(uvrpc_request_t* req, void* ctx)` (`include/uvrpc.h:200`): the callback receives a **request object**, not a bare `(msgid, params, size)` triple; msgid, method and payload all come off `req`. The registry is a uthash `method name → handler` map (`src/uvrpc_server.c:174,378,402`), and the method name is lowercased before lookup.

### Client side

```c
/* src/uvrpc_client.c:206 -- likewise a 4-parameter signature */
static void client_recv_callback(const uint8_t* data, size_t size,
                                 void* client_ctx, void* server_ctx);

/* src/uvrpc_client.c:206-240 -- symmetric with the server, plus a connect_callback */
uvbus_config_set_recv_callback(bus_config, client_recv_callback, client);
uvbus_config_set_connect_callback(bus_config, client_connect_callback, client);
client->uvbus = uvbus_client_new(bus_config);
```

Responses are **not looked up by walking `find_call()`**; the slot is hit directly by msgid modulo: `idx = msgid & (client->max_pending_callbacks - 1)` (`src/uvrpc_client.c:250`). The capacity must be a power of 2, a contract enforced in `src/uvrpc_config.c:106`.

### Encoding and error codes

Frame encoding/decoding is **internal**, declared in `src/uvrpc_flatbuffers.h` (not under `include/`):

```c
int uvrpc_encode_request(uint32_t msgid, const char* method, ...);   /* :16 */
int uvrpc_decode_request(const uint8_t* data, size_t size, ...);      /* :27 */
int uvrpc_decode_response(const uint8_t* data, size_t size, ...);     /* :31 -- three out-params, no separate error out-param */
```

`uvrpc_decode_response` only outputs `msgid`, `result`, `result_size`; error information lives in the `uvrpc_response_t` struct (`resp.status` / `resp.error_code` / `resp.error_message`, see `src/uvrpc_client.c:155-161`). These functions always return the **integer value** of the `uvrpc_error_t` enum, whose values are in `include/uvrpc.h:50-67`: `UVRPC_OK=0` through `UVRPC_ERROR_MAX_CLIENTS=-16`. **There is no `UVRPC_ERROR_ENCODE`**: an encoding failure returns `UVRPC_ERROR` (`-1`). A send failure is mapped by cause to `UVRPC_ERROR_TRANSPORT_BUSY` or `UVRPC_ERROR_TRANSPORT`, see `src/uvrpc_client.c:517-520`.

## Design advantages

### 1. Clear responsibilities
- **UVBus**: transport only, indifferent to content
- **UVRPC**: RPC semantics only, indifferent to transport details

### 2. Testability
- UVBus can test the transport layer independently
- UVRPC can test RPC logic with a mock UVBus

### 3. Extensibility
- A new transport protocol only changes UVBus
- A new RPC feature only changes UVRPC

### 4. Consistency
- Both follow the minimalist design principles
- Uniform error handling
- Uniform callback pattern

## Implementation notes

### UVBus implementation
1. Five transports (TCP/UDP/IPC/INPROC/SAMELOOP), one `.c` each, implementing the same 7-slot vtable (`include/uvbus.h:129-137`)
2. One interface and callback mechanism: server and client share the `uvbus_t` type
3. **Zero file-scope mutable globals, zero locks**: the INPROC/SAMELOOP endpoint registry is created and passed in by the caller (see "INPROC/SAMELOOP: the caller creates the registry" above), and no mutexes are used
4. Clear memory management, no leaks

### UVRPC implementation
1. Fully relies on UVBus for transport
2. Does not touch UVBus internals
3. Manages its own request/response state
4. Uses FlatBuffers for serialization

## Migration path

> The following is a completed historical migration (introducing UVBus + refactoring the RPC layer), kept as an architecture decision record.

1. **Simplify UVBus**
   - Remove complex abstractions
   - Provide a clear transport-layer interface
   - Ensure zero file-scope mutable globals: move INPROC/SAMELOOP state onto the per-loop registry rather than adding locks

2. **Refactor UVRPC**
   - Remove the old transport code (`uv_transport.c` / `uv_frame.c` / `uvrpc_khash.h`, deleted in `9917c7e`)
   - Build entirely on the new UVBus API
   - Ensure separation of concerns

3. **Test verification**
   - Test the UVBus transport layer on its own
   - Integration-test UVRPC + UVBus
   - Performance-test for regressions

## Summary

This design follows UVRPC's core philosophy:
- **Minimal**: both UVBus and UVRPC have minimal APIs
- **Zero threads**: everything runs in the event loop
- **Zero locks**: single-threaded model; INPROC/SAMELOOP share state through the caller-provided registry, not by locking
- **Zero file-scope mutable globals**: state passes through contexts or the per-loop registry

The clear separation of concerns means:
- code that is easier to understand and maintain
- simpler tests
- easier extension
- better performance
