# Server

A `uvrpc_server_t` owns one listening endpoint and a table of the clients it has
admitted. It dispatches decoded requests to the handlers registered by method
name and enforces `max_clients` (default 1024) against that table.

## The minimal round trip

Compiled from `docs/api-reference/examples/server_roundtrip.c`
(`gcc -Iinclude ... dist/lib/libuvrpc_full.a -lpthread -lm -lrt -ldl`), INPROC so
there is no port to pick:

```c
static void echo_handler(uvrpc_request_t* req, void* ctx) {
    printf("[server] method=%s params=%zu bytes\n", req->method, req->params_size);
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
}

int main(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_loop_registry(cfg, registry);
    uvrpc_config_set_address(cfg, "inproc://api-server");

    uvrpc_server_t* server = uvrpc_server_create(cfg);
    uvrpc_server_register(server, "echo", echo_handler, NULL);
    uvrpc_server_start(server);

    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    uvrpc_client_connect(client);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    const char* text = "hello";
    uvrpc_client_call(client, "echo", (const uint8_t*)text, strlen(text) + 1,
                      on_response, NULL);
    for (int i = 0; i < 50 && responses == 0; i++) uv_run(&loop, UV_RUN_NOWAIT);
    /* ... free client, server, registry, close loop ... */
}
```

Measured output:

```
[main] server started: 0
[server] method=echo params=6 bytes
[client] status=0 result=6 bytes
[main] clients=1 requests=1 responses=1
[main] loop close=0
```

## Handler contract

- The request is a stack value owned by the server. `method`, `params` and the
  rest point into the decoded frame, which is freed after the callback
  returns: copy anything you need later (`uvrpc_strdup`, `uvrpc_alloc` + memcpy).
- Answer during the callback with `uvrpc_request_send_response()` (or
  `_more()` for stream chunks). `uvrpc_request_free()` is a no-op kept for
  callers that pair it with the request they were given.
- A handler is the only one responsible for the answer: if it returns without
  sending one, the caller waits for its own deadline.
- Method names are case-insensitive, in registration and in dispatch:
  registering `echo` and then `Echo` returns `UVRPC_ERROR_ALREADY_EXISTS`.

## Lifecycle

| Call | Meaning |
|---|---|
| `uvrpc_server_create(config)` | Needs a loop and an address; the config is copied. |
| `uvrpc_server_start(server)` | Binds on the first call, idempotent while running, resumes admission after `stop()`. |
| `uvrpc_server_stop(server)` | Closes admission only. Existing clients keep being served and the listener stays bound. |
| `uvrpc_server_free(server)` | Closes the endpoint. Pending closes need loop turns afterwards. |

`uvrpc_server_get_client_count()` is the ledger the `max_clients` check uses;
`uvrpc_server_get_total_requests()` / `_responses()` are counters. A new client
beyond `max_clients` is answered with an error frame, not silently dropped.

See also the full [API index](./index).
