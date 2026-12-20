# Message ids and the frame codec

This page is for contributors: both headers it describes live under `src/`
(`uvrpc_msgid.h`, `uvrpc_flatbuffers.h`) and are not installed.

## Message ids

Every client owns a 32-bit sequence (`uvrpc_msgid_ctx_t`). The first id is 1 and
**0 is reserved for "no id"**: the server reads a 0 msgid as "there is nobody to
answer", and the generator skips 0 when the counter wraps.

```c
uvrpc_msgid_ctx_t* ids = uvrpc_msgid_ctx_new();
uint32_t msgid = uvrpc_msgid_next(ids);   /* 1, 2, 3 ... */

uvrpc_msgid_ctx_set_start(ids, UINT32_MAX);   /* 0 is never handed out */
uint32_t last = uvrpc_msgid_next(ids);        /* UINT32_MAX */
uint32_t after = uvrpc_msgid_next(ids);       /* 1 */
```

`uvrpc_config_set_msgid_offset()` shifts the start so several clients can share
one server without their ids colliding (0 = auto, which starts at 1). The
client's pending ring is indexed by `msgid & (max_pending_callbacks - 1)`; that
is why the ring size must be a power of two.

## The frame

One `RpcFrame` FlatBuffers table carries every RPC meaning: `type` (0 request,
1 response, 2 response-more, 3 response-error), `msgid`, `method`, `params`,
`result`, `error`. The transports prepend a 4-byte big-endian length; the frame
itself starts at the root offset.

Decoding never trusts an offset before verifying the frame (`verified_root`):
`uvrpc_decode_request()` / `uvrpc_decode_response()` reject anything the
FlatBuffers verifier does not accept, and `uvrpc_frame_msgid_or_zero()` is the
same check when only the msgid is wanted.

## Example

Compiled from `docs/api-reference/examples/codec_roundtrip.c`:

```c
uvrpc_encode_request(msgid, "echo", (const uint8_t*)"hi", 3, &frame, &size);
uvrpc_get_frame_type(frame, size);
uvrpc_decode_request(frame, size, &got_id, &method, &params, &params_size);
uvrpc_free_decoded(method);
uvrpc_free_encoded(frame);
```

Measured output:

```
[main] msgid=1 frame=64 bytes type=0
[main] first bytes: 08 00 00 00
[main] decode rc=0 msgid=1 method=echo params=hi
[main] msgid probe rc=0 msgid=1
[main] wrap: 4294967295 then 1
```

`08 00 00 00` is the FlatBuffers root offset, not the transport's length prefix
-- that one is added by the socket drivers.

See also the full [API index](./index).
