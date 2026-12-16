# UVRPC Code-Generated API Design

## Design principles

### Core goals
- **Type safety**: generated code provides compile-time type checking
- **Minimal usage**: users only call generated functions
- **Zero boilerplate**: all necessary code is generated
- **Full encapsulation**: users never touch UVRPC/UVBus internals

## User workflow

### 1. Define a service (FlatBuffers DSL)

The DSL is an ordinary FlatBuffers schema plus an `rpc_service` declaration: requests and responses must each be declared as tables first, and the service only writes "method → (request table): response table". Below is the real, runnable `schema/rpc_api.fbs` from this repo (excerpt):

```flatbuffers
namespace rpc;

table MathAddRequest {
    a: int32;
    b: int32;
}

table MathAddResponse {
    result: int32;
}

/* service declaration: Method(RequestType):ResponseType; */
rpc_service MathService {
    Add(MathAddRequest):MathAddResponse;
    Subtract(MathSubtractRequest):MathSubtractResponse;
    Multiply(MathMultiplyRequest):MathMultiplyResponse;
    Divide(MathDivideRequest):MathDivideResponse;
}
```

::: warning Not grpc-style inline parameter tables
`Add(int32 a, int32 b): int32` is **not supported**. A method signature can only reference declared tables, because the generated code reads and writes them through flatcc; scalar parameters without a corresponding table are rejected during parsing.
:::

#### Method attribute: `(oneway)`

Add `(oneway)` after a method declaration and the client returns as soon as it has sent, preparing no callback for a response; the server writes back no frame either:

```fbs
attribute "oneway";          // flatcc requires custom attributes to be declared first

rpc_service AuditService {
    Record(AuditRequest):EmptyResponse (oneway);
    History(HistoryRequest):HistoryResponse;
}
```

The generated code then emits a wrapper **without a callback parameter** (`uvrpc_auditservice_Record(client, request)`), and `_sync` / `_all` / `_any` are not generated either. This used to be inferred from "the response table is named `EmptyResponse`"; that shortcut is gone because renaming a table would change the wire format, far too costly. The response table can be named anything; only this attribute matters.

`(stream)` likewise comes from the method declaration (multi-response stream).

### 2. Generate the code

```bash
# flatcc is installed by setup_deps.sh into deps/flatcc/bin
python3 tools/uvrpcc.py schema/rpc_api.fbs -o generated/ \
    --flatcc deps/flatcc/bin/flatcc
```

One `rpc_service` produces five files (using `MathService` as the example):

| File | Contents |
|---|---|
| `rpc_mathservice_api.h` | Public declarations: server/client lifecycle + async and `_sync` versions of each method |
| `rpc_mathservice_server_stub.c` | The dispatch callback registered with UVRPC, which forwards to the `..._handle_request` you implement |
| `rpc_mathservice_client.c` | Serialization + send for each method |
| `rpc_mathservice_rpc_common.{h,c}` | Request/response POJOs for the methods, plus `..._all` / `..._any` combined calls |

Plus flatcc's own `rpc_api_reader.h` / `rpc_api_builder.h` and `flatbuffers_common_{reader,builder}.h`.

### 3. Using the generated API on the server

The server only implements **one function**: `uvrpc_<service>_handle_request`. The generated stub decodes the frame, dispatches to you by `method_name`, and sends the response back through native UVRPC objects.

```c
#include "generated/rpc_mathservice_api.h"

/* Declared in the generated header; you must implement it */
uvrpc_error_t uvrpc_mathservice_handle_request(const char* method_name,
                                              const void* request,
                                              uvrpc_request_t* req) {
    if (strcmp(method_name, "Add") == 0) {
        /* must use _as_root to dereference the flatbuffer root offset; casting the pointer straight to a table reads the wrong place */
        rpc_MathAddRequest_table_t r = rpc_MathAddRequest_as_root(request);
        int32_t a = rpc_MathAddRequest_a(r);
        int32_t b = rpc_MathAddRequest_b(r);

        flatcc_builder_t builder;
        flatcc_builder_init(&builder);
        rpc_MathAddResponse_start_as_root(&builder);
        rpc_MathAddResponse_result_add(&builder, a + b);
        rpc_MathAddResponse_end_as_root(&builder);

        size_t size;
        void* buf = flatcc_builder_finalize_buffer(&builder, &size);
        uvrpc_request_send_response(req, UVRPC_OK, buf, size);
        flatcc_builder_free(buf);
        flatcc_builder_clear(&builder);
        return UVRPC_OK;
    }
    return UVRPC_ERROR_NOT_FOUND;
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvrpc_server_t* server = uvrpc_mathservice_create_server(&loop, "tcp://127.0.0.1:5555", NULL);
    if (!server) return 1;
    if (uvrpc_mathservice_start_server(server) != UVRPC_OK) return 1;

    uv_run(&loop, UV_RUN_DEFAULT);

    uvrpc_mathservice_free_server(server);
    uv_loop_close(&loop);
    return 0;
}
```

### 3a. Which .c you link decides what you implement

If you link `<service>_server_stub.c`, you must implement that service's `uvrpc_<service>_handle_request`: the stub references it, and without it you get an undefined reference at link time. A client-only program needs no handler at all, so do **not** dump every `.c` from the generated directory onto the link line just to be safe.

| What you link | What you must provide |
| --- | --- |
| `<service>_server_stub.c` | `uvrpc_<service>_handle_request()` |
| `<service>_client.c` | nothing |
| `<service>_rpc_common.c` | nothing |

Merging the generated sources of two schemas into one variable is a natural thing to do and will drag unrelated demos into link errors. Link per service.

### 4. Using the generated API on the client

Each method comes two ways: `uvrpc_<service>_<Method>` (callback style) and `uvrpc_<service>_<Method>_sync` (internally `uvrpc_async`, optionally with a timeout).

Note that the request side takes a **POJO**, not a flatbuffers table pointer. Similar names, different things:

| Type | Defined in | What it is |
| --- | --- | --- |
| `rpc_MathAddRequest_t` | generated by the tool, `*_rpc_common.h` | plain struct `{int32_t a; int32_t b;}` |
| `rpc_MathAddRequest_table_t` | flatcc's reader header | pointer into a parsed buffer |

The wrapper accepts the former and serializes it for you. Passing the return value of `_as_root()` (the latter) gets you a `-Wincompatible-pointer-types` warning and is also wrong at runtime.

The API is **asymmetric**: requests take POJOs, but the response delivered to the callback is still raw bytes, which you must parse yourself with `rpc_MathAddResponse_as_root(resp->result)`.

```c
#include "generated/rpc_mathservice_api.h"

/* The callback both sends and wraps up, so carry the client and the loop along */
typedef struct { uvrpc_client_t* client; uv_loop_t* loop; } session_t;

static void on_add(uvrpc_response_t* resp, void* ctx) {
    session_t* s = (session_t*)ctx;

    if (resp->status != UVRPC_OK) {
        printf("Add failed: %d\n", resp->status);
    } else {
        rpc_MathAddResponse_table_t r = rpc_MathAddResponse_as_root(resp->result);
        printf("Add result: %d\n", rpc_MathAddResponse_result(r));
    }

    uv_stop(s->loop);          /* otherwise UV_RUN_DEFAULT never returns: the connection handle stays active */
}

static void on_connect(int status, void* ctx) {
    session_t* s = (session_t*)ctx;
    if (status != 0) {
        fprintf(stderr, "connect failed: %d\n", status);
        uv_stop(s->loop);
        return;
    }
    rpc_MathAddRequest_t req = { .a = 10, .b = 20 };
    uvrpc_mathservice_Add(s->client, on_add, s, &req);
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    session_t s = { .loop = &loop };
    s.client = uvrpc_mathservice_create_client(&loop, "tcp://127.0.0.1:5555",
                                               NULL, on_connect, &s);
    if (!s.client) return 1;

    /* create_client already initiated the connection; requests are sent in on_connect.
     * Connecting is asynchronous: never race it with an RPC call here. */
    uv_run(&loop, UV_RUN_DEFAULT);

    uvrpc_mathservice_free_client(s.client);
    uv_loop_close(&loop);
    return 0;
}
```

The synchronous form (`_sync` internally uses `uvrpc_async` to drive the owning loop until the response arrives or `timeout_ms` expires):

```c
rpc_MathAddRequest_t req = { .a = 10, .b = 20 };
rpc_MathAddResponse_t resp;
uvrpc_error_t err = uvrpc_mathservice_Add_sync(client, &resp, &req, 5000 /* ms */);
if (err == UVRPC_OK) printf("result = %d\n", resp.result);
```

## Generated API structure

### Server-side API

```c
/* Implemented by you: one entry point for all methods, dispatched by method_name */
uvrpc_error_t uvrpc_mathservice_handle_request(const char* method_name,
                                              const void* request,
                                              uvrpc_request_t* req);

/* Lifecycle. The handle type is the generic uvrpc_server_t; there is no per-service type */
uvrpc_server_t* uvrpc_mathservice_create_server(uv_loop_t* loop, const char* address);
uvrpc_error_t   uvrpc_mathservice_start_server(uvrpc_server_t* server);
void            uvrpc_mathservice_stop_server(uvrpc_server_t* server);
void            uvrpc_mathservice_free_server(uvrpc_server_t* server);
```

### Client-side API

```c
/* The handle type is the generic uvrpc_client_t; callback/ctx are passed through to
 * uvrpc_client_connect_with_callback() and may be NULL */
uvrpc_client_t* uvrpc_mathservice_create_client(uv_loop_t* loop,
                                                const char* address,
                                                uvrpc_connect_callback_t callback,
                                                void* ctx);
void uvrpc_mathservice_free_client(uvrpc_client_t* client);

/* Requests/responses are plain structs (in rpc_common.h), not generated handle types */
typedef struct { int32_t a; int32_t b; } rpc_MathAddRequest_t;
typedef struct { int32_t result; }       rpc_MathAddResponse_t;

/* Callback style: callback is the standard uvrpc_callback_t, and receives a flatcc buffer */
uvrpc_error_t uvrpc_mathservice_Add(uvrpc_client_t* client,
                                    uvrpc_callback_t callback, void* ctx,
                                    const rpc_MathAddRequest_t* request);

/* Synchronous style: timeout_ms lives here, not on any config */
uvrpc_error_t uvrpc_mathservice_Add_sync(uvrpc_client_t* client,
                                         rpc_MathAddResponse_t* response,
                                         const rpc_MathAddRequest_t* request,
                                         uint64_t timeout_ms);
```

`rpc_common` also has combined calls: `uvrpc_mathservice_add_all(...)` fires several requests for the same method concurrently and waits for all of them, `..._any(...)` takes whichever finishes first; both also accept `timeout_ms`.

The structs returned by the two combined calls **own** copies of strings (`uvrpc_strdup`); free them with the matching `uvrpc_<svc>_<Method>_result_free()` / `..._results_free()`; `_results_free` also frees the array allocated by `_all()` itself. `_any()` writes the struct only when it returns `UVRPC_OK`, so zero-initialize it before the call.

## Naming conventions

### Prefix rules

Generated symbols all carry prefixes so they do not pollute the user namespace:

| Source | Generated name | Example |
|---|---|---|
| Service name | `uvrpc_<service_lower>_<verb>` | `uvrpc_mathservice_create_server` |
| Method (async) | `uvrpc_<service_lower>_<Method>` | `uvrpc_mathservice_Add` |
| Method (sync) | previous plus `_sync` | `uvrpc_mathservice_Add_sync` |
| Request/response struct | `rpc_<Table>Request_t` / `rpc_<Table>Response_t` | `rpc_MathAddRequest_t` |
| Flat table access | flatcc's `rpc_<Table>_as_root` / `_a` etc. | `rpc_MathAddResponse_result(r)` |
| File names | `rpc_<schema>_<service>_{api.h,client.c,server_stub.c,rpc_common.{h,c}}` | `rpc_mathservice_api.h` |

`service_lower` is the whole service name lowercased (`MathService` → `mathservice`); the table prefix comes from the schema's `namespace`.

### Advantages

1. **No name clashes**: every generated symbol has a uniform prefix
2. **Namespace isolation**: user code never collides with generated code
3. **Clear ownership**: you can tell generated code at a glance
4. **IDE friendly**: autocomplete finds generated functions easily
5. **UVRPC is not hidden**: handles are still `uvrpc_server_t` / `uvrpc_client_t`, so you can use the generic API directly when needed (e.g. calling `uvrpc_client_call_batch()` yourself); the generated layer adds no opaque wrapping

## Code generator implementation

### Generator structure

```python
class RPCCodeGenerator:
    def __init__(self, schema_file):
        self.schema = self.parse_schema(schema_file)
        self.services = self.extract_services(self.schema)

    def generate_server_header(self, service):
        """Generate the server header"""
        template = """
#ifndef {SERVICE}_SERVER_H
#define {SERVICE}_SERVER_H

#include "uvrpc.h"
#include "{service}_flatbuffers.h"

#ifdef __cplusplus
extern "C" {{
#endif

/* server type */
typedef struct {Service}_server {Service}_server_t;

/* user-implemented handlers (fixed function names, declared by the generator) */
{HANDLER_DECLARATIONS}

/* create the server */
{Service}_server_t* {Service}_server_create(uv_loop_t* loop,
                                              const char* address);

/* send responses */
{SEND_RESPONSE_FUNCTIONS}

/* start/stop */
void {Service}_server_start({Service}_server_t* server);
void {Service}_server_stop({Service}_server_t* server);

/* free */
void {Service}_server_free({Service}_server_t* server);

#ifdef __cplusplus
}}
#endif

#endif /* {SERVICE}_SERVER_H */
"""
        return template.format(...)

    def generate_client_header(self, service):
        """Generate the client header"""
        template = """
#ifndef {SERVICE}_CLIENT_H
#define {SERVICE}_CLIENT_H

#include "uvrpc.h"
#include "{service}_flatbuffers.h"

#ifdef __cplusplus
extern "C" {{
#endif

/* client type */
typedef struct {Service}_client {Service}_client_t;

/* create the client */
{Service}_client_t* {Service}_client_create(uv_loop_t* loop,
                                              const char* address);

/* connect/disconnect */
void {Service}_client_connect({Service}_client_t* client);
void {Service}_client_disconnect({Service}_client_t* client);

/* response types */
{RESPONSE_TYPES}

/* response callback types */
{CALLBACK_TYPES}

/* RPC calls */
{CALL_FUNCTIONS}

/* free */
void {Service}_client_free({Service}_client_t* client);

#ifdef __cplusplus
}}
#endif

#endif /* {SERVICE}_CLIENT_H */
"""
        return template.format(...)

    def generate_server_impl(self, service):
        """Generate the server implementation file"""
        template = """
#include "{service}_server.h"

/* server internals */
struct {Service}_server {{
    uvrpc_server_t* uvrpc_server;
    uv_loop_t* loop;
    char* address;
}};

/* user-implemented handlers (declared by the generator, implemented by the user) */
extern void {EXTERNAL_HANDLER_DECLARATIONS}

/* handler wrappers (call the user functions internally) */
{HANDLER_WRAPPERS}

/* create the server */
{Service}_server_t* {Service}_server_create(uv_loop_t* loop,
                                              const char* address) {{
    struct {Service}_server* server = uvrpc_calloc(1, sizeof(*server));
    server->loop = loop;
    server->address = uvrpc_strdup(address);

    /* create the UVRPC server */
    uvrpc_config_t* config = uvrpc_config_new();
    uvrpc_config_set_loop(config, loop);
    uvrpc_config_set_address(config, address);

    server->uvrpc_server = uvrpc_server_create(config);
    uvrpc_config_free(config);

    /* automatically register all handlers (calling the user functions) */
    {AUTO_REGISTER_HANDLERS}

    return ({Service}_server_t*)server;
}}

/* send response implementations */
{SEND_RESPONSE_IMPLEMENTATIONS}

/* start/stop */
void {Service}_server_start({Service}_server_t* server) {{
    uvrpc_server_start(server->uvrpc_server);
}}

void {Service}_server_stop({Service}_server_t* server) {{
    uvrpc_server_stop(server->uvrpc_server);
}}

/* free */
void {Service}_server_free({Service}_server_t* server) {{
    if (server) {{
        if (server->uvrpc_server) {{
            uvrpc_server_free(server->uvrpc_server);
        }}
        if (server->address) {{
            uvrpc_free(server->address);
        }}
        uvrpc_free(server);
    }}
}}
"""
        return template.format(...)

    def generate_client_impl(self, service):
        """Generate the client implementation file"""
        template = """
#include "{service}_client.h"

/* client internals */
struct {Service}_client {{
    uvrpc_client_t* uvrpc_client;
    uv_loop_t* loop;
    char* address;
}};

/* create the client */
{Service}_client_t* {Service}_client_create(uv_loop_t* loop,
                                              const char* address) {{
    struct {Service}_client* client = uvrpc_calloc(1, sizeof(*client));
    client->loop = loop;
    client->address = uvrpc_strdup(address);

    /* create the UVRPC client */
    uvrpc_config_t* config = uvrpc_config_new();
    uvrpc_config_set_loop(config, loop);
    uvrpc_config_set_address(config, address);

    client->uvrpc_client = uvrpc_client_create(config);
    uvrpc_config_free(config);

    return ({Service}_client_t*)client;
}}

/* connect/disconnect */
void {Service}_client_connect({Service}_client_t* client) {{
    uvrpc_client_connect(client->uvrpc_client);
}}

void {Service}_client_disconnect({Service}_client_t* client) {{
    uvrpc_client_disconnect(client->uvrpc_client);
}}

/* RPC call implementations */
{CALL_IMPLEMENTATIONS}

/* free */
void {Service}_client_free({Service}_client_t* client) {{
    if (client) {{
        if (client->uvrpc_client) {{
            uvrpc_client_free(client->uvrpc_client);
        }}
        if (client->address) {{
            uvrpc_free(client->address);
        }}
        uvrpc_free(client);
    }}
}}
"""
        return template.format(...)
```

## Characteristics of the generated code

### 1. Fully type-safe
- Explicit parameter types
- Compile-time type checking
- Fewer runtime errors

### 2. Zero boilerplate
- No hand-written serialization
- No hand-written networking
- No callback bookkeeping

### 3. Minimal API
- Clear, readable function names
- Explicit parameter types
- Uniform return values

### 4. Fully encapsulated
- Users never touch the UVRPC API
- Users never touch the UVBus API
- Users never touch the libuv API

## Advanced features

### Async callbacks

The callback type is the generic `uvrpc_callback_t` with a `uvrpc_response_t*` argument: `resp->result` points at the flatcc buffer, read it with `rpc_<Table>..._as_root()`, and the pointer is valid only during the callback.

### Timeout control

The waiting wrappers `_sync` and `_all` / `_any` take an explicit `timeout_ms` argument (`0` means no timeout): they drive the loop until the response arrives or the timeout expires. For async callbacks, `uvrpc_config_set_timeout()` / `uvrpc_client_set_timeout()` give each request a deadline (30 seconds by default, `0` disables it): expired requests are delivered to the callback as `UVRPC_ERROR_TIMEOUT` and their slot is returned, with notification no later than that client's next call. See the `uvrpc_config_set_timeout()` section in the API reference for details.

### Retry

Generated code contains no retry logic; it calls `uvrpc_client_call()`, which re-submits synchronously only if `uvrpc_client_set_max_retries()` set a value (an immediate retry in the same process, without pumping the loop). For retries with backoff use `uvrpc_async_retry_with_backoff()`.

### Array fields: `[string]`, `[Table]`, scalar arrays

The generated bindings handle three array shapes: scalar arrays (`[ubyte]`, `[int32]`, ...), table arrays (`[LogEntry]`), and string vectors (`[string]`), plus ordinary single `string` fields. Neither `[string]` nor `[Table]` can be memcpy'd wholesale by value: each `[string]` element points at a string inside the response buffer, each `[Table]` element is itself an inline table, and the buffer is already freed by the time `_sync()` returns. The generated code therefore **copies element by element**: `calloc()` for the pointer array, `uvrpc_strdup()` per element, and `uvrpc_<svc>_<Method>_response_free()` / `..._result_free()` / `..._results_free()` `uvrpc_free()` each element and then `free()` the array itself.

The rule matches that of a single string: every element the caller receives can independently be promoted to long-term storage, but must be returned through the generated free function; an empty vector arrives as a `NULL` pointer with `_size` 0, and freeing it is a no-op. The request direction is the reverse: the caller supplies a `const char*` array, encoding writes each element into the builder, and a `NULL` element is encoded as an empty string.

`tests/generated_strings_test.c` (`ctest -R generated_strings`) covers round trips, empty vectors, combined calls, and freeing; it is the regression net for this contract.

Scalar arrays (`[int32]`, `[double]`, `[bool]`, `[ubyte]`, ...) are read and written per element, not per byte: on the request side use flatcc's `<Table>_<field>_create()` for that field, on the response side use `flatbuffers_<T>_vec_at()` per element. Both are decided by the schema's element type, so `[int32]` never degrades into "the first N bytes" and does not depend on host byte order.

`tests/schema/shapes.fbs` + `tests/generated_shapes_test.c` (`ctest -R generated_shapes`) pin this shape matrix: int32 / double / bool scalar vectors, string vectors, and table arrays in one table, with `_sync` / `_all` / `_any` and both free functions fully covered, plus empty vectors. Without this table, two pieces of generated code were never compiled: "non-`ubyte` scalar vectors in a response" and "`[Table]` responses".

Nested arrays (an array inside a table-array element, e.g. `Item.tags` as `[string]` within `items: [Item]`) are not supported, and the generator exits with an error: elements are generated field by field, so that shape would compile but hand out pointers into a freed buffer. When you need such a structure, split it into a separate request layer.

### Buffer ownership

The generated client.c and the examples in the repo free buffers from `flatcc_builder_finalize_buffer()` with `free()`. That is correct: flatcc uses its own allocator (malloc by default), not `uvrpc_alloc`. So **never** hand a flatcc buffer to `uvrpc_free()`; under a mimalloc or custom-allocator build that is a cross-heap free.

::: tip The library follows the same rule internally (fixed 2026-09-29)
Encoding functions like `uvrpc_encode_request()` return exactly such flatcc-allocated buffers. The library used to free them with `uvrpc_free()`: under the system-allocator build both come from the same place and nothing shows, but under a mimalloc build that was a cross-heap free (and a **silent** one: measured, `mi_free()` on a `malloc()` pointer reports nothing and exits 0). Now `src/uvrpc_client.c` and `src/uvrpc_server.c` uniformly call `uvrpc_free_encoded()` (`src/uvrpc_flatbuffers.h`, an internal header wrapping `free()`). No test guards this boundary: no existing build configuration can observe a violation. It is held by structure: when changing a free site, recognize `uvrpc_free_encoded()`, not `uvrpc_free()`.
:::

## Summary

The generated API is designed to be:

1. **Type-safe**: all types checked at compile time
2. **Minimal to use**: users only call generated functions
3. **Zero boilerplate**: all code is generated
4. **Fully encapsulated**: users never touch internals
5. **Feature-rich**: async, timeouts, retries, and more

Users need to know nothing about UVRPC, UVBus, or libuv; they just use the generated API.
