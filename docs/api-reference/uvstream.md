# Streaming responses

One request can produce many response frames. There is no framework-level
stream state: the client's pending slot simply stays held until a final frame
arrives, and the callback runs once per frame.

## Sending

Two equivalent ways from a handler:

```c
/* explicit: intermediate frames, then a final one */
uvrpc_request_send_response_more(req, chunk, chunk_size);
uvrpc_request_send_response(req, UVRPC_OK, last, last_size);

/* or one helper: is_last = 0 sends ResponseMore, 1 ends the stream */
uvrpc_response_send_stream(req, chunk, chunk_size, is_last);
```

Compiled from `docs/api-reference/examples/stream_response.c`:

```c
static void stream_handler(uvrpc_request_t* req, void* ctx) {
    const char* parts[3] = {"alpha", "beta", "gamma"};
    for (int i = 0; i < 3; i++) {
        uvrpc_response_send_stream(req, (const uint8_t*)parts[i],
                                   strlen(parts[i]) + 1, i == 2);
    }
}
```

## Receiving

The callback runs for each frame; `uvrpc_response_is_stream_more()` and
`uvrpc_response_is_stream_end()` classify it.

Measured output:

```
[server] sending alpha (more)
[client] more: alpha
[server] sending beta (more)
[client] more: beta
[server] sending gamma (last)
[client] end:  gamma
[main] chunks=3 ended=1
[main] loop close=0
```

## Rules that matter

- A `ResponseMore` frame is **not** a completed call: the pending slot and the
  concurrency quota stay held, so combinators such as `uvrpc_async_all()` count
  only final answers. A handler that forgets the final frame strands the
  caller's slot and quota until the deadline.
- Error frames are final answers, like normal responses.
- `resp->result` is valid only until the callback returns; each frame has its
  own.
- A oneway request has no response frames at all, streamed or otherwise.

See also the full [API index](./index).
