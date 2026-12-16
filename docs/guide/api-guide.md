# UVRPC API Usage Guide

## Important principle

**The user is responsible for running the event loop**

Neither the UVRPC client nor the server runs the libuv event loop. The user must:
1. Create their own event loop
2. Inject the loop into the configuration
3. Call uv_run() to run the event loop

## Server usage

### Basic flow

```c
// 1. Create the event loop (the user's job)
uv_loop_t loop;
uv_loop_init(&loop);

// 2. Create the config and inject the loop
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);  // inject the user's loop
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

// 3. Create the server
uvrpc_server_t* server = uvrpc_server_create(config);
if (!server) {
    fprintf(stderr, "Failed to create server\n");
    return 1;
}

// 4. Register the handler
void my_handler(uvrpc_request_t* req, void* ctx) {
    // handle the request
    uvrpc_request_send_response(req, UVRPC_OK, result, result_size);
}

uvrpc_server_register(server, "my_method", my_handler, NULL);

// 5. Start the server (does not run the loop)
if (uvrpc_server_start(server) != UVRPC_OK) {
    fprintf(stderr, "Failed to start server\n");
    return 1;
}

// 6. Run the event loop (the user's job)
uv_run(&loop, UV_RUN_DEFAULT);

// 7. Clean up
uvrpc_server_stop(server);
uvrpc_server_free(server);
uvrpc_config_free(config);
uv_loop_close(&loop);
```

### Key points

- ✅ `uvrpc_server_start()` only starts listening; it does not run the loop
- ✅ The user must call `uv_run()` to handle events
- ✅ The user controls when to stop the loop

## Client usage

### Basic flow

```c
// 1. Create the event loop (the user's job)
uv_loop_t loop;
uv_loop_init(&loop);

// 2. Create the config and inject the loop
uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);  // inject the user's loop
uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);

// 3. Create the client
uvrpc_client_t* client = uvrpc_client_create(config);
if (!client) {
    fprintf(stderr, "Failed to create client\n");
    return 1;
}

// 4. Connect to the server (does not run the loop)
if (uvrpc_client_connect(client) != UVRPC_OK) {
    fprintf(stderr, "Failed to connect\n");
    return 1;
}

// 5. Run the event loop to handle the connection (the user's job)
for (int i = 0; i < 50; i++) {
    uv_run(&loop, UV_RUN_ONCE);  // handle connection events
}

// 6. Call an RPC method
void on_response(uvrpc_response_t* resp, void* ctx) {
    // handle the response
}

uint8_t params[] = {10, 20};
uvrpc_client_call(client, "add", params, sizeof(params), on_response, NULL);

// 7. Run the event loop to handle the response (the user's job)
for (int i = 0; i < 50; i++) {
    uv_run(&loop, UV_RUN_ONCE);  // handle response events
}

// 8. Disconnect
uvrpc_client_disconnect(client);

// 9. Clean up
uvrpc_client_free(client);
uvrpc_config_free(config);
uv_loop_close(&loop);
```

### Key points

- ✅ `uvrpc_client_connect()` only starts connecting; it does not run the loop
- ✅ The user must call `uv_run()` to handle connection events
- ✅ The user must call `uv_run()` to handle response events
- ✅ The user controls when the loop runs

## Event loop run modes

### UV_RUN_DEFAULT

```c
uv_run(&loop, UV_RUN_DEFAULT);
```
- Runs until there are no active handles
- Suited to long-running servers

### UV_RUN_ONCE

```c
uv_run(&loop, UV_RUN_ONCE);
```
- Processes one event loop iteration
- Suited to clients and batch processing
- Gives precise control over when processing happens

### UV_RUN_NOWAIT

```c
uv_run(&loop, UV_RUN_NOWAIT);
```
- Does not block, only processes currently pending events
- Suited to non-blocking polling

## Typical use cases

### Long-running server

```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
// ... configure ...

uvrpc_server_t* server = uvrpc_server_create(config);
// ... register handlers ...

uvrpc_server_start(server);

// Run until a signal arrives
uv_run(&loop, UV_RUN_DEFAULT);

uvrpc_server_stop(server);
uvrpc_server_free(server);
uv_loop_close(&loop);
```

### Request-response client

```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
// ... configure ...

uvrpc_client_t* client = uvrpc_client_create(config);
uvrpc_client_connect(client);

// Wait for the connection
for (int i = 0; i < 50; i++) {
    uv_run(&loop, UV_RUN_ONCE);
}

// Send the request
uvrpc_client_call(client, "method", params, size, callback, NULL);

// Wait for the response
for (int i = 0; i < 50; i++) {
    uv_run(&loop, UV_RUN_ONCE);
}

uvrpc_client_disconnect(client);
uvrpc_client_free(client);
uv_loop_close(&loop);
```

### Batch operations

```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);
// ... configure ...

uvrpc_client_t* client = uvrpc_client_create(config);
uvrpc_client_connect(client);

// Wait for the connection
for (int i = 0; i < 50; i++) {
    uv_run(&loop, UV_RUN_ONCE);
}

/* Batch send: methods and params are arrays, and each request needs its own callback and ctx.
 * count reserves N in-flight slots at once; exceeding max_concurrent returns
 * UVRPC_ERROR_RATE_LIMITED directly (the whole batch is not sent). */
const char* methods[] = {"method1", "method2", "method3"};
const uint8_t* params[] = {data1, data2, data3};
size_t sizes[] = {size1, size2, size3};
uvrpc_callback_t cbs[] = {cb1, cb2, cb3};
void* ctxs[] = {ctx1, ctx2, ctx3};

int ret = uvrpc_client_call_batch(client, methods, params, sizes, cbs, ctxs, 3);

// Wait for all responses
for (int i = 0; i < 100; i++) {
    uv_run(&loop, UV_RUN_ONCE);
}

uvrpc_client_disconnect(client);
uvrpc_client_free(client);
uv_loop_close(&loop);
```

## Multiple instances

Since the user runs the loop, creating several independent instances is easy:

```c
// Server 1
uv_loop_t loop1;
uv_loop_init(&loop1);

uvrpc_config_t* config1 = uvrpc_config_new();
uvrpc_config_set_loop(config1, &loop1);
uvrpc_config_set_address(config1, "tcp://127.0.0.1:5555");

uvrpc_server_t* server1 = uvrpc_server_create(config1);
uvrpc_server_start(server1);

// Server 2
uv_loop_t loop2;
uv_loop_init(&loop2);

uvrpc_config_t* config2 = uvrpc_config_new();
uvrpc_config_set_loop(config2, &loop2);
uvrpc_config_set_address(config2, "tcp://127.0.0.1:5556");

uvrpc_server_t* server2 = uvrpc_server_create(config2);
uvrpc_server_start(server2);

// Run both servers (on different loops)
// Each loop can run on its own thread
```

## Common mistakes

### ❌ Wrong: expecting start/connect to run the loop

```c
uvrpc_server_start(server);  // expecting the loop to run automatically
// wait for a response...  // never fires
```

### ✅ Correct: run the loop yourself

```c
uvrpc_server_start(server);
uv_run(&loop, UV_RUN_DEFAULT);  // the user runs the loop
```

### ❌ Wrong: forgetting to inject the loop

```c
uvrpc_config_t* config = uvrpc_config_new();
// forgot uvrpc_config_set_loop(config, &loop);
uvrpc_server_t* server = uvrpc_server_create(config);  // may fail
```

### ✅ Correct: inject the loop

```c
uv_loop_t loop;
uv_loop_init(&loop);

uvrpc_config_t* config = uvrpc_config_new();
uvrpc_config_set_loop(config, &loop);  // inject the loop
uvrpc_server_t* server = uvrpc_server_create(config);
```

## Summary

**UVRPC design principles**:

1. **The user controls the event loop**
   - The user creates and initializes the loop
   - The user calls uv_run() to run the loop
   - The user decides when to stop the loop

2. **UVRPC does not run the loop**
   - server_start() only starts listening
   - client_connect() only starts connecting
   - All operations are asynchronous

3. **Full control**
   - The user can control exactly when events are processed
   - The user can integrate with an existing event loop
   - The user can customize the event loop strategy

This design ensures maximum flexibility and control.
