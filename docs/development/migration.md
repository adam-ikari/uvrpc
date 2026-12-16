# UVRPC Migration Guide

## Migrating from an older version

### Architecture changes

The old version used this stack:
- ZeroMQ (via uvzmq)
- msgpack (via mpack)
- Custom DSL code generation

The new version uses:
- Native libuv transports
- FlatBuffers (via FlatCC)
- A simplified API

### API changes

#### Configuration

**Old version**:
```c
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
```

**New version** (the transport type must be specified):
```c
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);
```

#### Server creation

**Old version**:
```c
uvrpc_server_t* server = uvrpc_server_create(config);
```

**New version** (same):
```c
uvrpc_server_t* server = uvrpc_server_create(config);
```

#### Client connection

**Old version**:
```c
uvrpc_client_t* client = uvrpc_client_create(config);
uvrpc_client_connect(client);
```

**New version** (same):
```c
uvrpc_client_t* client = uvrpc_client_create(config);
uvrpc_client_connect(client);
```

#### Handler functions

**Old version**:
```c
void handler(uvrpc_request_t* req, void* ctx) {
    // req->params is msgpack-encoded
}
```

**New version**:
```c
void handler(uvrpc_request_t* req, void* ctx) {
    // req->params is raw bytes (FlatBuffers)
    // accessible directly, no extra parsing needed
}
```

#### Callback functions

**Old version**:
```c
void callback(uvrpc_response_t* resp, void* ctx) {
    // resp->result is msgpack-encoded
}
```

**New version**:
```c
void callback(uvrpc_response_t* resp, void* ctx) {
    // resp->result is raw bytes (FlatBuffers)
    // accessible directly, no extra parsing needed
}
```

### Serialization changes

#### msgpack → FlatBuffers

**Old version (msgpack)**:
```c
// Encode
mpack_writer_t writer;
mpack_writer_init(&writer, buffer, buffer_size);
mpack_write_str(&writer, "method");
mpack_start_array(&writer);
mpack_write_bin(&writer, data, data_size);
mpack_finish_array(&writer);

// Decode
mpack_reader_t reader;
mpack_reader_init(&reader, data, size);
char* method = mpack_read_str(&reader, &len);
```

**New version (FlatBuffers)**:
```c
// Encode
flatcc_builder_t builder;
flatcc_builder_init(&builder);
flatbuffers_string_ref_t method_ref = flatbuffers_string_create_str(&builder, method);
flatbuffers_uint8_vec_ref_t data_ref = flatbuffers_uint8_vec_create(&builder, data, data_size);
uvrpc_RpcFrame_start_as_root(&builder);
uvrpc_RpcFrame_method_add(&builder, method_ref);
uvrpc_RpcFrame_params_add(&builder, data_ref);
uvrpc_RpcFrame_end_as_root(&builder);

// Decode
uvrpc_RpcFrame_table_t frame = uvrpc_RpcFrame_as_root(buffer);
const char* method = uvrpc_RpcFrame_method(frame);
flatbuffers_uint8_vec_t data = uvrpc_RpcFrame_params(frame);
```

### Transport layer changes

#### ZeroMQ → libuv

**Old version (ZeroMQ)**:
- ZeroMQ wrapped by uvzmq
- Connection management handled for you
- Built-in message queues

**New version (libuv)**:
- Native libuv transports used directly
- The transport type must be specified explicitly
- Lower latency and higher performance

#### INPROC/SAMELOOP: the registry is now passed in by the caller (2026-09-30)

These two transports used to hang the endpoint registry on `uv_loop_t::data`, libuv's only per-loop
user field. Deciding "is this pointer ours" required dereferencing it, and libuv 1.47's
`uv_loop_init()` preserves that field as-is, so `uv_loop_t loop; uv_loop_init(&loop);`
(the pattern libuv's own documentation shows) left stack garbage there, crashing roughly once in five runs in testing.

The registry is now created by the caller and passed to every config that needs to talk to each other, and the framework no longer touches the loop:

**Old version**:
```c
/* No registry needed, the framework hung itself on loop->data */
uvrpc_config_set_loop(server_config, &loop);
uvrpc_config_set_loop(client_config, &loop);
```

**New version**:
```c
uvbus_loop_registry_t* reg = uvbus_loop_registry_new();
uvrpc_config_set_loop(server_config, &loop);
uvrpc_config_set_loop_registry(server_config, reg);
uvrpc_config_set_loop(client_config, &loop);
uvrpc_config_set_loop_registry(client_config, reg);
/* ... after freeing the server and client: */
uvbus_loop_registry_free(reg);
```

TCP/UDP/IPC do not need a registry; one passed in is ignored. INPROC/SAMELOOP without one report an error
when the transport is created: the framework has no hidden per-loop or process-level state to fall back on, so
two unrelated endpoints cannot "accidentally" connect.

This is a deliberate breaking change with no compatibility layer kept: keeping the old fallback would keep the original trap.

### Memory allocation changes

#### Allocator

The allocator is chosen at **compile time** with `-DUVRPC_ALLOCATOR_DEFAULT=system|mimalloc`.
There is no pluggable allocator at runtime: `uvrpc_custom_allocator_t` and `UVRPC_ALLOCATOR_CUSTOM`
were removed, because pluggability needs a global function pointer table, which conflicts with the "zero mutable globals" principle.
`uvrpc_allocator_init()` is kept with a signature that takes only a type; passing a non-compile-time type is logged and ignored.

### Migration steps

1. **Update dependencies**
   - Remove ZeroMQ and msgpack
   - Add FlatCC and mimalloc
   - Run `./scripts/setup_deps.sh`

2. **Update configuration**
   - Add the transport type to every config
   - Add the communication type to every config

3. **Update serialization**
   - Replace msgpack encode/decode with FlatBuffers
   - Update data access patterns

4. **Update tests**
   - Update unit tests to the new API
   - Update integration tests to the new transport layer

5. **Verify**
   - Run unit tests: `./dist/bin/uvrpc_tests`
   - Run integration tests: `./dist/bin/test_tcp`
   - Run performance tests: `./dist/bin/perf_benchmark 100000 inproc`

### Compatibility notes

- **Incompatible**: the new version is not compatible with the old version
- **Data format**: FlatBuffers is not compatible with msgpack
- **Wire protocol**: native libuv transports are not compatible with ZeroMQ

### Performance comparison

| Metric | Old version (ZeroMQ + msgpack) | New version (libuv + FlatBuffers) |
|-----|--------------------------|------------------------------|
| Throughput | ~80k ops/s | ~100k+ ops/s |
| Average latency | ~3ms | ~2ms |
| Memory usage | Higher | Lower |
| Serialization overhead | Medium | Lower |

### Example comparison

#### Server

**Old version**:
```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");

uvrpc_server_t* server = uvrpc_server_create(config);
uvrpc_server_register(server, "echo", echo_handler, NULL);
uvrpc_server_start(server);

uv_run(&loop, UV_RUN_DEFAULT);
```

**New version**:
```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

uvrpc_server_t* server = uvrpc_server_create(config);
uvrpc_server_register(server, "echo", echo_handler, NULL);
uvrpc_server_start(server);

uv_run(&loop, UV_RUN_DEFAULT);
```

#### Client

**Old version**:
```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");

uvrpc_client_t* client = uvrpc_client_create(config);
uvrpc_client_connect(client);

uint8_t data[] = {0x01, 0x02, 0x03};
uvrpc_client_call(client, "method", data, sizeof(data), callback, NULL);

uv_run(&loop, UV_RUN_DEFAULT);
```

**New version**:
```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

uvrpc_client_t* client = uvrpc_client_create(config);
uvrpc_client_connect(client);

uint8_t data[] = {0x01, 0x02, 0x03};
uvrpc_client_call(client, "method", data, sizeof(data), callback, NULL);

uv_run(&loop, UV_RUN_DEFAULT);
```

### FAQ

#### Q: Why was ZeroMQ removed?

A: Native libuv transports give lower latency and better performance while reducing dependencies.

#### Q: Why use FlatBuffers instead of msgpack?

A: FlatBuffers give better performance and stronger type safety, and support zero-copy access.

#### Q: Do I need to rewrite all my code?

A: Most of the API is unchanged; mainly the configuration and serialization parts need updating.

#### Q: How much faster is it?

A: The new version is about 25% higher in throughput and about 33% lower in latency.

#### Q: Which transports are supported?

A: TCP, UDP, IPC, and INPROC, more than the old version.

### Getting help

If you run into problems while migrating:

1. See the [API reference](/api/)
2. See the [design philosophy document](/guide/design-philosophy)
3. Run the example programs: `./dist/bin/simple_server` and `./dist/bin/simple_client`
4. File an issue: https://github.com/adam-ikari/uvrpc/issues
