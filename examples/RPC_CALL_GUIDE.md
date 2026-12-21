# UVRPC Call Style Selection Guide

## Quick decision tree

```
Do you need to send a response?
├─ No → use Oneway RPC (NULL callback)
│   - Logging
│   - Event notification
│   - Heartbeat
│   └─ Example: scenario_3_oneway_logging.c
│
└─ Yes → do you need multiple responses?
    ├─ No → use Request-Response (uvrpc_request_send_response)
    │   - Query operations
    │   - Computation
    │   - Status checks
    │   └─ Example: scenario_1_simple_request_response.c
    │
    └─ Yes → use Streaming (uvrpc_request_send_response_more + uvrpc_request_send_response)
        - Large file transfer
        - Real-time data streams
        - Paginated queries
        - └─ Example: scenario_2_streaming_data_transfer.c
```

## Detailed scenario comparison

### 1. Request-Response

**Use cases**:
- ✅ Query user information
- ✅ Perform computations
- ✅ Check service status
- ✅ Fetch configuration data

**API usage**:
```c
// Server side
uvrpc_request_send_response(req, UVRPC_OK, result, result_size);

// Client
uvrpc_client_call(client, "Method", params, params_size, callback, ctx);
```

**Characteristics**:
- One request → one response
- The most common pattern
- Simple and direct
- Synchronous semantics (wait for the response after sending the request)

---

### 2. Streaming Response

**Use cases**:
- ✅ Large file transfer (chunked)
- ✅ Real-time data streams (logs, sensors)
- ✅ Paginated query results
- ✅ Batch data processing

**API usage**:
```c
// Server side
for (int i = 0; i < num_chunks - 1; i++) {
    uvrpc_request_send_response_more(req, chunk, chunk_size);  // type=2
}
uvrpc_request_send_response(req, UVRPC_OK, last_chunk, last_size);  // type=1

// Client
void callback(uvrpc_response_t* resp, void* ctx) {
    if (uvrpc_response_is_stream_more(resp)) {
        // handle an intermediate response
    } else if (uvrpc_response_is_stream_end(resp)) {
        // handle the final response
    }
}
```

**Characteristics**:
- One request → many responses
- The client must detect the end of the stream
- Suited to large data transfers
- Asynchronous semantics (receive responses one after another after sending the request)

**Key points**:
- Server side: the first N-1 responses use `uvrpc_request_send_response_more()`
- Server side: the final response uses `uvpc_request_send_response()`
- Client: use `uvrpc_response_is_stream_more()` to detect intermediate responses
- Client: use `uvrpc_response_is_stream_end()` to detect the final response

---

### 3. Oneway RPC

**Use cases**:
- ✅ Logging
- ✅ Event notification
- ✅ Heartbeat
- ✅ Metrics reporting
- ✅ Performance monitoring data reporting

**API usage**:
```c
// Server side
void handler(uvrpc_request_t* req, void* ctx) {
    // handle the request
    // note: no response is sent
}

// Client
uvrpc_client_call(client, "Method", params, params_size, NULL, NULL);  // NULL callback
```

**Characteristics**:
- Sends the request only, never waits for a response
- Highest throughput
- Lowest latency
- No delivery guarantee (a UDP trait)
- Suited to high-frequency calls

**Key points**:
- Client: a NULL callback argument means oneway mode
- Server side: do not call any `uvrpc_request_send_response*()` function
- The UDP transport is recommended

---

### 4. Broadcast Mode

**Use cases**:
- ✅ Message push
- ✅ Event broadcast
- ✅ Real-time status updates
- ✅ Multi-subscriber systems

**API usage**:
```c
// Publisher: a uvbus server sends one frame to every connected client
uvbus_broadcast(server_bus, message, message_size);

// Subscriber: a uvbus client receives it through its recv callback
uvbus_config_set_recv_callback(cfg, on_message, ctx);
```

**Characteristics**:
- One-to-many communication
- The publisher does not care how many subscribers there are
- Subscribers can join/leave at any time

**Key points**:
- There is no `uvrpc_server_publish()`: fan-out is a UVBus feature, not an RPC
  mode, and the code generator refuses services named `Broadcast...`
- `uvbus_broadcast()` is server-side; a client answers with `uvbus_send()` or
  `uvbus_send_to()`
- `uvbus_broadcast()` is exercised by the `uvbus_broadcast_tests` CTest; `examples/uvbus_standalone_test.c` is a running client/server that receives through the recv callback

---

## Transport selection advice

### TCP transport
- **Use cases**: request-response, streaming responses
- **Characteristics**: reliable, ordered, connection-oriented
- **Performance**: medium

### UDP transport
- **Use cases**: oneway RPC, broadcast mode
- **Characteristics**: unreliable, unordered, connectionless
- **Performance**: highest

### IPC transport
- **Use cases**: local inter-process communication
- **Characteristics**: efficient, locally optimized
- **Performance**: high

### INPROC transport
- **Use cases**: inter-module communication within one process
- **Characteristics**: fastest, zero-copy
- **Performance**: highest

---

## Performance comparison

| Mode | Throughput | Latency | Reliability | Use cases |
|------|--------|------|--------|----------|
| Request-Response | High | Medium | High | Queries, computation |
| Streaming | Medium-high | Low | High | File transfer, data streams |
| Oneway | Very high | Very low | Low | Logging, monitoring |
| Broadcast | High | Low | Low | Push, notification |

---

## Common mistakes

### Mistake 1: using an ordinary callback in a streaming scenario
```c
// ❌ Wrong: cannot receive multiple responses
void callback(uvrpc_response_t* resp, void* ctx) {
    // only the first response arrives
}

// ✅ Correct: detect the end of the stream
void callback(uvrpc_response_t* resp, void* ctx) {
    if (uvrpc_response_is_stream_more(resp)) {
        // handle an intermediate response
    } else if (uvrpc_response_is_stream_end(resp)) {
        // handle the final response
    }
}
```

### Mistake 2: sending a response in a Oneway scenario
```c
// ❌ Wrong: Oneway should not send a response
void handler(uvrpc_request_t* req, void* ctx) {
    process_request(req);
    uvrpc_request_send_response(req, UVRPC_OK, NULL, 0);  // wrong!
}

// ✅ Correct: just handle it, send no response
void handler(uvrpc_request_t* req, void* ctx) {
    process_request(req);
    // send no response
}
```

### Mistake 3: forgetting to send the end-of-stream marker
```c
// ❌ Wrong: the client never sees the end of the stream
void stream_handler(uvrpc_request_t* req, void* ctx) {
    for (int i = 0; i < 5; i++) {
        uvrpc_request_send_response_more(req, chunk, size);  // all type=2
    }
    // forgot the final response
}

// ✅ Correct: send the end-of-stream marker
void stream_handler(uvrpc_request_t* req, void* ctx) {
    for (int  i= 0; i < 4; i++) {
        uvrpc_request_send_response_more(req, chunk, size);  // type=2
    }
    uvrpc_request_send_response(req, UVRPC_OK, last_chunk, size);  // type=1
}
```

---

## Example program index

| Example | File name | Scenario | Mode |
|------|--------|------|------|
| 1 | scenario_1_simple_request_response.c | Addition | Request-Response |
| 2 | scenario_2_streaming_data_transfer.c | File transfer | Streaming |
| 3 | scenario_3_oneway_logging.c | Logging | Oneway |
| 4 | scenario_4_broadcast_mode.c | Message push | Broadcast |
| 5 | scenario_5_mixed_mode_api.c | RESTful API | Mixed |

---

## Selection advice

Choose according to your business needs:

**Need reliable communication?**
- Yes → use Request-Response or Streaming
- No → consider Oneway or Broadcast

**Need high throughput?**
- Yes → use Oneway or Broadcast
- No → use Request-Response or Streaming

**Need multiple responses?**
- Yes → use Streaming
- No → use Request-Response

**One-to-many communication?**
- Yes → use Broadcast
- No → use Request-Response or Streaming or Oneway

**Local communication?**
- Same process → use INPROC
- Different process → use IPC
- Remote → use TCP or UDP

**Need guaranteed delivery?**
- Yes → use TCP
- No → UDP is fine
