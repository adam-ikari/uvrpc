# Client

A `uvrpc_client_t` is one connection (or, for UDP, one peer address) plus the
pending-callback ring that routes answers back to the call that asked. One
`uvrpc_config_t` creates both ends: the client reads `loop`, `address`,
`transport`, `timeout_ms`, `max_concurrent`, `max_pending_callbacks` and
`msgid_offset` from it.

## Calls, oneway and batch

Compiled from `docs/api-reference/examples/client_calls.c`:

```c
uvrpc_client_set_timeout(client, 1000);
uvrpc_client_connect(client);

const uint8_t one[] = "one";
uvrpc_client_call(client, "echo", one, sizeof(one), on_answer, "call");

const uint8_t note[] = "fire and forget";
uvrpc_client_call_oneway(client, "note", note, sizeof(note));

const char* methods[2] = {"echo", "echo"};
const uint8_t* params[2] = {(const uint8_t*)"b0", (const uint8_t*)"b1"};
size_t sizes[2] = {3, 3};
uvrpc_callback_t callbacks[2] = {on_answer, on_answer};
void* contexts[2] = {"batch 0", "batch 1"};
uvrpc_client_call_batch(client, methods, params, sizes, callbacks, contexts, 2);
```

Measured output:

```
[client] call: status=0 result=one
[client] call: 0
[server] oneway note: fire and forget
[client] oneway: 0
[client] batch 0: status=0 result=b0
[client] batch 1: status=0 result=b1
[client] batch: 0
[main] answers=3 pending=0
[main] loop close=0
```

The callback runs before `uvrpc_client_call()` returns on INPROC: the
in-process transports deliver inline. On TCP/IPC the answer arrives on a later
loop turn, so do not assume either order.

## What the return code means

| Code | When |
|---|---|
| `UVRPC_OK` | The call was sent (or, for `_oneway`, handed to the transport). The answer comes through the callback. |
| `UVRPC_ERROR_NOT_CONNECTED` | The client is not connected -- including after the peer closed and the close was processed. |
| `UVRPC_ERROR_RATE_LIMITED` | The `max_concurrent` quota is full. It fails immediately rather than queueing. |
| `UVRPC_ERROR_CALLBACK_LIMIT` | The pending ring has no free slot (raise `max_pending_callbacks` or lower `max_concurrent`). |
| `UVRPC_ERROR_TRANSPORT_BUSY` | The transport refused the write (buffer full); retry later. |

`uvrpc_client_set_max_retries()` makes `uvrpc_client_call()` retry a call that
was refused synchronously; `uvrpc_client_call_no_retry()` never does. The
default is 0 retries.

## Lifetime

- `resp->result` is valid until the callback returns; copy it if you keep it.
- `uvrpc_client_free()` disconnects and releases the pending slots; queued
  closes need loop turns afterwards.
- `uvrpc_client_connect()` is idempotent while connected.

See also the full [API index](./index).
