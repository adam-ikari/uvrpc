# How UVRPC wraps UVBus

This document explains the seam between the RPC layer and the transport layer. The conclusion: **users only see the UVRPC API; UVBus is hidden inside `uvrpc_server_t` / `uvrpc_client_t`**; the seam is just `uvbus_send` / `uvbus_send_to` plus a 4-parameter receive callback.

## Layering

```mermaid
graph TD
    A[user code<br/>uvrpc_server_create<br/>uvrpc_client_call] --> B[UVRPC<br/>RPC semantics]
    B --> B1[request/response management]
    B --> B2[serialization<br/>FlatCC]
    B --> B3[method routing]
    B --> B4[callback ring buffer]
    B -->|frame bytes| C[UVBus<br/>transport abstraction]
    C --> C1[5 vtable implementations<br/>tcp/udp/ipc/inproc/sameloop]
    C --> C2[connection management]
    C --> C3[byte send/receive]
    C --> D[libuv<br/>event loop]
    style A fill:#f0f0f0
    style B fill:#e1f5ff
    style C fill:#fff4e6
    style D fill:#f9f9f9
```

## The real server-side wiring

### Structs

`src/uvrpc_server.c:28-52` (real field names):

```c
typedef struct handler_entry {
    char* name;
    uvrpc_handler_t handler;
    void* ctx;
    UT_hash_handle hh;          /* uthash: method name -> handler */
} handler_entry_t;

struct uvrpc_server {
    uv_loop_t* loop;
    char* address;
    uvbus_t* uvbus;             /* the single transport handle */
    handler_entry_t* handlers;  /* uthash head, initially NULL */
    int is_running;
    int current_clients;
    int max_clients;
    void** client_ctxs;         /* deduplicated array of seen connections */
    int client_ctxs_capacity;
    uvrpc_context_t* ctx;
    uint64_t total_requests, total_responses;
};
```

The handler table is uthash (`HASH_FIND_STR` / `HASH_ADD_STR`, `src/uvrpc_server.c:174,378,402`); method names are lowercased before comparison. The server struct has no `next_msgid`; request IDs are generated on the client by `uvrpc_msgid_next(client->msgid_ctx)`.

### Creation: everything through `uvbus_config_*`

`src/uvrpc_server.c:272-302`:

```c
uvbus_config_t* bus_config = uvbus_config_new();
uvbus_config_set_loop(bus_config, config->loop);
/* the transport type is uvbus_transport_type_t, no mapping needed */
uvbus_config_set_transport(bus_config, config->transport);
uvbus_config_set_address(bus_config, server->address);
uvbus_config_set_recv_callback(bus_config, server_recv_callback, server);
server->uvbus = uvbus_server_new(bus_config);
uvbus_config_free(bus_config);      /* values copied out; address is a uvrpc_strdup copy */
```

Instance-level functions like `uvbus_server_set_recv_callback()` / `uvbus_server_listen()` / `uvbus_server_free()` **do not exist**. Callbacks can only be set through config **before** `uvbus_server_new()`; the real bus-side names are `uvbus_listen` / `uvbus_stop` / `uvbus_free` (`include/uvbus.h:279-384`). The comment at `src/uvrpc_server.c:283` literally says "no mapping needed": UVRPC's config uses `uvbus_transport_type_t` (`include/uvrpc.h:215-223`), with **no** `uvrpc_transport_type_t` enum layer and no `convert_transport_type()`.

### Startup and error mapping

`uvrpc_server_start()` calls `uvbus_listen()` and maps UVBus error codes **in place** to RPC error codes (`src/uvrpc_server.c:311-322`):

```c
uvbus_error_t err = uvbus_listen(server->uvbus);
if (err != UVBUS_OK) {
    switch (err) {
        case UVBUS_ERROR_ALREADY_EXISTS: return UVRPC_ERROR_ALREADY_EXISTS;
        case UVBUS_ERROR_NO_MEMORY:      return UVRPC_ERROR_NO_MEMORY;
        case UVBUS_ERROR_INVALID_PARAM:  return UVRPC_ERROR_INVALID_PARAM;
        default:                         return UVRPC_ERROR_TRANSPORT;
    }
}
```

There is no single `convert_uvbus_error()`: each entry point maps the branches it cares about. On the client side the send path distinguishes `UVBUS_ERROR_BUFFER_FULL → UVRPC_ERROR_TRANSPORT_BUSY`, and a refused connect distinguishes `UVBUS_ERROR_INVALID_PARAM → UVRPC_ERROR_INVALID_PARAM` (an unusable address is the caller's argument, not the transport); everything else becomes `UVRPC_ERROR_TRANSPORT` (`src/uvrpc_client.c`).

`uvrpc_server_stop()` only clears `is_running`: it does **not** close the transport, so the listener stays bound, and `uvrpc_server_start()` after it resumes admission instead of listening again (`uvbus_listen()` is idempotent for a bus that is already up). The actual disconnect happens in `uvrpc_server_free()` → `uvbus_free()`.

### Receive callback

```c
/* src/uvrpc_server.c:59 -- the real signature has 4 parameters */
static void server_recv_callback(const uint8_t* data, size_t size,
                                 void* client_ctx, void* server_ctx);
```

`client_ctx` identifies the connection the message came from, and `server_ctx` is the `server` passed at creation. The callback does three things:

1. **Connection dedup + limit rejection**: linearly scan `client_ctxs[]` to see whether this is a new connection; if it is new and the server is stopped or `current_clients >= max_clients`, it reads the msgid from the frame (only after the FlatCC verifier accepted it, `uvrpc_frame_msgid_or_zero()`), encodes a `RESPONSE_ERROR` frame with `uvrpc_encode_error()` and sends it back to that peer before returning. The error is a frame type of its own, not an `[error_code][len][message]` convention squeezed into `data`.
2. Decode the `RpcFrame`, look up the handler by `method` in the uthash table.
3. Build a `uvrpc_request_t` and invoke the handler. The handler type is `typedef void (*uvrpc_handler_t)(uvrpc_request_t* req, void* ctx)` (`include/uvrpc.h:200`): it gets a **request object**, not a `(msgid, params, size)` triple.

Replies always go through `uvbus_send_to(server->uvbus, resp, resp_size, client_ctx)` (`src/uvrpc_server.c:116,221,443,478,511`). The real fields of `uvrpc_request_t` (`include/uvrpc.h:231-239`): `server`, `msgid`, `method`, `params`, `params_size`, `client_ctx`, `user_data`.

## The real client-side wiring

Real fields of `struct uvrpc_client` (`src/uvrpc_client.c`, excerpt):

```c
struct uvrpc_client {
    uv_loop_t* loop;
    char* address;
    uvbus_t* uvbus;
    int is_connected;
    int is_connecting;                  /* one connect attempt at a time */
    uvrpc_msgid_ctx_t* msgid_ctx;        /* msgid generator, not a bare next_msgid */
    uvrpc_context_t* ctx;
    uvrpc_connect_callback_t user_connect_callback;  void* user_connect_ctx;
    pending_callback_t** pending_callbacks;           /* callback routing table */
    int max_pending_callbacks;                        /* must be a power of 2 */
    int max_concurrent;      /* in-flight request quota */
    int current_concurrent;  /* number of registered pending callbacks, oneway excluded */
    int timeout_ms;          /* request deadline; 0 = disabled */
    int sweep_active_deadlines;  uint64_t sweep_min_deadline_ms;  /* sweep index */
    int ref_count;           /* connect attempts hold one */
    int max_retries;
};
```

The creation flow mirrors the server (`uvrpc_client_create()`), except it goes through `uvbus_client_new()` and also sets a `uvbus_config_set_connect_callback()`.

### Connecting is asynchronous

```c
/* src/uvrpc_client.c -- abbreviated: the hold/refund around uvbus_connect is
 * what keeps the client alive until the callback, and is omitted here */
int uvrpc_client_connect(uvrpc_client_t* client) {
    if (client->is_connected) return UVRPC_OK;
    if (!connect_begin(client)) return UVRPC_ERROR_INVALID_STATE; /* one at a time */
    connect_close_previous(client);  /* a stale attempt is closed, not overwritten */
    client->ref_count++;             /* hold until the callback */
    uvbus_error_t err = uvbus_connect(client->uvbus);
    if (err != UVBUS_OK) {
        client->is_connecting = 0;
        client_drop_connect_hold(client);
        return err == UVBUS_ERROR_INVALID_PARAM ? UVRPC_ERROR_INVALID_PARAM
                                                : UVRPC_ERROR_TRANSPORT;
    }
    /* note: is_connected is set by the async callback */
    return UVRPC_OK;
}
```

Returning `UVRPC_OK` does **not** mean connected. And `uvrpc_client_call()` returns `UVRPC_ERROR_NOT_CONNECTED` outright when not connected (`include/uvrpc.h:54`). UVRPC has **no** `uvrpc_is_connected()`: `uvbus_is_connected()` exists, but `uvbus_t` is not visible to RPC users. So the right approach is `uvrpc_client_connect_with_callback()` (`include/uvrpc.h:588`), issuing calls from the connect callback.

Note that `uvrpc_client_connect()` (`include/uvrpc.h:578`) **takes no callback parameter**: it just initiates the connection and returns. To do something once connected you must use `connect_with_callback`; similar names, different signatures.

`connect_with_callback` rewrites `uvbus->config.connect_cb` and the transport object's callback slot in place: this is the **only** path that changes callbacks after `uvbus_*_new()`. It is a controlled exception; do not read it as evidence that a setter API exists.

### Routing responses

`client_recv_callback` in `src/uvrpc_client.c` also has the 4-parameter signature. After decoding a response it does **not** search by walking; it hits the slot directly by msgid:

```c
uint32_t idx = msgid & (client->max_pending_callbacks - 1);   /* :250 */
pending_callback_t* pending = client->pending_callbacks[idx];
if (pending && pending->msgid == msgid) { /* build uvrpc_response_t and invoke the callback */ }
```

The user callback type is `typedef void (*uvrpc_callback_t)(uvrpc_response_t* resp, void* ctx)` (`include/uvrpc.h:190`): status, error code, error text, and result bytes all live on `resp` (`resp->status` / `error_code` / `error_message` / `result` / `result_size` / `frame_type`, `include/uvrpc.h:247-256`), not as `(error, result, size, ctx)` parameters.

When `frame_type == 2` (ResponseMore) the slot is **kept**; a final frame -- `Response` or `ResponseError` -- clears it (`src/uvrpc_client.c`).

## User code examples (real API)

### Server

```c
#include "uvrpc.h"

static void add_handler(uvrpc_request_t* req, void* ctx) {
    if (req->params_size < 2 * sizeof(int32_t)) {
        uvrpc_response_send_error(req, UVRPC_ERROR_INVALID_PARAM, "expected two int32");
        return;
    }
    const int32_t* a = (const int32_t*)req->params;
    int32_t result = a[0] + a[1];
    uvrpc_response_send(req, (const uint8_t*)&result, sizeof(result));
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_config_t* config = uvrpc_config_new();
    uvrpc_config_set_loop(config, &loop);
    uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
    uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

    uvrpc_server_t* server = uvrpc_server_create(config);
    uvrpc_server_register(server, "Calculator.Add", add_handler, NULL);
    uvrpc_server_start(server);

    uv_run(&loop, UV_RUN_DEFAULT);

    uvrpc_server_free(server);      /* internally stops, then uvbus_free() */
    uvrpc_config_free(config);
    uv_loop_close(&loop);
    return 0;
}
```

The three real reply functions: `uvrpc_response_send()` (`include/uvrpc.h:528`), `uvrpc_response_send_error()` (`:538`), `uvrpc_response_send_stream()` (`:553`).

### Client

```c
#include "uvrpc.h"

static void on_response(uvrpc_response_t* resp, void* ctx) {
    if (resp->status == UVRPC_OK && resp->result_size >= sizeof(int32_t)) {
        printf("Result: %d\n", *(const int32_t*)resp->result);
    } else {
        printf("Error %d: %s\n", resp->error_code,
               resp->error_message ? resp->error_message : "(none)");
    }
}

static void on_connected(int status, void* ctx) {
    uvrpc_client_t* client = (uvrpc_client_t*)ctx;
    if (status != 0) { fprintf(stderr, "connect failed: %d\n", status); return; }
    int32_t args[2] = {10, 20};
    uvrpc_client_call(client, "Calculator.Add",
                      (const uint8_t*)args, sizeof(args), on_response, NULL);
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_config_t* config = uvrpc_config_new();
    uvrpc_config_set_loop(config, &loop);
    uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
    uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

    uvrpc_client_t* client = uvrpc_client_create(config);
    uvrpc_client_connect_with_callback(client, on_connected, client);

    uv_run(&loop, UV_RUN_DEFAULT);

    uvrpc_client_free(client);
    uvrpc_config_free(config);
    uv_loop_close(&loop);
    return 0;
}
```

> For complete, compilable references, trust `examples/` and `docs/quick-start.md`.

## Properties of this encapsulation

1. **Users need not know UVBus exists**: no `uvbus_t` appears in RPC API signatures. When you need the lower layer you can use `include/uvbus.h` directly; it is a public header.
2. **Adding transports does not touch the RPC layer**: five drivers implement the same 7-slot vtable (`include/uvbus.h:129-137`), and the RPC layer only calls `uvbus_send*()`.
3. **Threads/locks are guaranteed by both layers**: neither the RPC layer nor the transport layer has locks or threads; INPROC/SAMELOOP shared state lives in a registry the caller creates and passes in (`src/uvbus_loop_registry.h`), which is neither process-global nor stored on the loop.
4. **Backward compatibility**: the RPC layer API is stable, and UVBus internal optimizations stay transparent to users.
5. **Testable layers**: UVBus has its own transport tests (`tests/uvbus_test.c`, `tests/uvbus_simple_test.c`, `tests/unit/test_uvbus.cpp`), while RPC tests run on **real** transports: there is no mock transport implementation.

## Notes

- **Lifetime of the `params` / `result` pointers**: `req->params` in a handler points at frame data and is invalid after the callback returns; `resp->result` in a callback is freed by the framework when the callback ends (the IMPORTANT block at `include/uvrpc.h:258-272`). Keep a copy if you need it beyond the callback.
- **flatcc buffers come from flatcc's own allocator**: the bytes returned by `uvrpc_encode_*()` come from `flatcc_builder_finalize_buffer()`, and flatcc does not know which allocator uvrpc uses. Free these buffers with `flatcc_builder_aligned_free()`, **never** with `uvrpc_free()`, which under a mimalloc build is a different heap. Internally the library expresses this rule with `uvrpc_free_encoded()` (`src/uvrpc_flatbuffers.h`).

  > This mistake fails **silently**: under a mimalloc build, freeing a flatcc buffer with `uvrpc_free()` means `mi_free()` on a `malloc()` pointer, which reports nothing and exits 0. So it can only be guarded by people, not by tests.
  >
  > The repo once had a custom-allocator build in which `uvrpc_free()` was a pool that only recognized pointers it had allocated, so a cross-heap free was caught by CI immediately. It required global state to store function pointers, conflicting with "zero mutable globals", so it was removed. The cost of the removal was checked: there are 231 `uvrpc_free()` call sites and 97 `uvrpc_alloc()` allocation sites in the library, with **0** violations in either direction, tests and examples are correct too, and `uvrpc_encode_*()` is not public API (it lives in `src/`, not `include/`), so the risk stays inside the repo. **There is no known defect to guard**, so no detection mechanism is added: the rule is documented where `uvrpc_free_encoded()` is defined, which is more reliable than a text-matching check that would break on the next refactor.
- **`max_clients` set to 0 does not mean "unlimited"**: `src/uvrpc_server.c:259` turns 0 into the default 1024; there is no unlimited mode (the header comment used to say "0 = unlimited", corrected on 2026-09-29).
- **INPROC connection checks are O(connections seen)**: `client_ctxs` is deduplicated by linear scan (`src/uvrpc_server.c:70-76`); with many short connections that cost lands on the receive hot path.
