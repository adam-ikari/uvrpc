# UVRPC Boundary Value Test Documentation

## Overview

Boundary value tests verify how the UVRPC framework behaves under various boundary conditions and extreme cases. These tests make sure the system runs correctly with minimum values, maximum values, empty values, and other boundary cases.

## Test suites

### 1. Simplified boundary value tests (test_boundary_simple.c)

This suite focuses on the boundary conditions of the streaming response API and does not involve real network communication.

#### Test cases

1. **Stream end detection (type=1)**
   - Verify `uvrpc_response_is_stream_end()` correctly identifies type=1
   - Verify `uvrpc_response_is_stream_more()` returns false for type=1

2. **Stream more detection (type=2)**
   - Verify `uvrpc_response_is_stream_more()` correctly identifies type=2
   - Verify `uvrpc_response_is_stream_end()` returns false for type=2

3. **Invalid frame type**
   - Verify invalid frame types (e.g. 99) are handled correctly
   - Make sure they are not wrongly identified as stream end or stream more

4. **NULL response**
   - Verify NULL pointer handling
   - Make sure there is no crash or undefined behavior

5. **Empty response (zero size)**
   - Verify a response with result_size=0
   - Make sure empty data is handled correctly

6. **Single-byte response**
   - Verify the smallest non-zero data size (1 byte)
   - Make sure single-byte data is handled correctly

7. **Large response (10KB)**
   - Verify handling of large data
   - Make sure memory allocation is correct

8. **Error response**
   - Verify a response in an error state
   - Make sure the error response type is correct

9. **Frame type boundary values**
   - Test type=0 (Request)
   - Test type=1 (Response)
   - Test type=2 (ResponseMore)
   - Test type=255 (maximum byte value)

10. **Result size boundary values**
    - Test result_size=0
    - Test result_size=1
    - Test result_size=255
    - Test result_size=65535 (maximum uint16)

11. **Message ID boundary values**
    - Test msgid=0
    - Test msgid=1
    - Test msgid=UINT32_MAX

12. **Status code boundary values**
    - Test UVRPC_OK (0)
    - Test UVRPC_ERROR (-1)
    - Test negative status codes

#### Test results

```
Total tests: 33
Passed: 33
Failed: 0
```

### 2. Stream response unit tests (test_stream_response.c)

This suite focuses on unit tests for the streaming response feature, including encoding, decoding, and frame type detection.

#### Test cases

Six groups, 13 assertions:

1. **Stream end detection** -- type=1 is end, not more
2. **Stream more detection** -- type=2 is more, not end
3. **Frame type field** -- Request 0, Response 1, ResponseMore 2
4. **NULL response handling** -- both checks are safe on NULL
5. **Empty response handling** -- zero-size result keeps the type decision
6. **Invalid frame type** -- neither end nor more

#### Test results

```
13 passed, 0 failed
```

### 3. Full-stack boundary tests (test_boundary_values.c)

Real client/server traffic on a loop, with the edges exercised end to end:
10 groups, 138 assertions.

1. **Empty request**
2. **Maximum request size**
3. **Single-byte request**
4. **NULL params**
5. **Zero-length response**
6. **Stream with a single chunk**
7. **Stream with many chunks**
8. **Oneway with a NULL callback**
9. **Ring at the maximum pending callbacks**
10. **Error response**

#### Test results

```
Total tests: 138
Passed: 138
Failed: 0
```

## Running the tests

### Run all boundary value tests

```bash
# from the repository root, with a configured build
ctest --test-dir build -R 'boundary_values|boundary_simple|stream_response' --output-on-failure
```

### Run a specific test

```bash
ctest --test-dir build -R boundary_simple --output-on-failure
# or the binary itself (CMake writes test binaries to dist/bin)
./dist/bin/boundary_simple
```

## Boundary value categories

### Data size boundaries

- **Zero bytes**: test empty data and empty arguments
- **Single byte**: test the smallest non-zero data
- **Large data**: test a 10KB data chunk
- **Maximum values**: test UINT16_MAX and UINT32_MAX

### Frame type boundaries

- **type=0**: Request (sent by the client)
- **type=1**: Response (final response)
- **type=2**: ResponseMore (intermediate response)
- **type=255**: invalid maximum byte value
- **type=99**: random invalid value

### Status code boundaries

- **UVRPC_OK (0)**: success status
- **UVRPC_ERROR (-1)**: general error
- **Negative status codes**: various error cases

### Pointer boundaries

- **NULL pointer**: verify null pointer handling
- **Valid pointer**: verify normal pointer use

## API functions covered by the tests

### Streaming response API

- `uvrpc_response_is_stream_end()` - detect stream end
- `uvrpc_response_is_stream_more()` - detect stream more

### FlatBuffers encode/decode API

- `uvrpc_encode_request()` - encode a request
- `uvrpc_decode_request()` / `uvrpc_decode_response()` - decode a frame
- `uvrpc_encode_response()` - encode a response
- `uvrpc_encode_response_more()` - encode a stream response
- `uvrpc_encode_error()` - encode an error

## Testing best practices

1. **Independent tests**: each test case runs on its own and does not depend on other tests
2. **Clear assertions**: use the TEST_ASSERT macro to give clear failure messages
3. **Boundaries first**: test minimum, maximum, and zero values first
4. **Error handling**: verify error cases are handled correctly
5. **Memory management**: make sure allocated memory is freed correctly

## Known limitations

1. **Network latency**: the simplified tests do not involve real network communication
2. **Concurrency**: the current tests are mostly single-threaded
3. **Performance**: boundary value tests do not include performance benchmarks

## Future improvements

1. **Integration tests**: add more boundary tests for real network scenarios
2. **Concurrency tests**: add multi-threaded concurrency boundary tests
3. **Stress tests**: add boundary condition tests under high load
4. **Performance tests**: add performance tests for boundary cases

## Contributing

When adding a new boundary value test:

1. Decide which boundary condition to test
2. Create an independent test function
3. Assert with the TEST_ASSERT macro
4. Add a clear test description
5. Update this document

## References

- [UVRPC API documentation](../../docs/API_REFERENCE.md)
- [Unit test guide](../../docs/QUICK_START.md)
- [FlatBuffers documentation](https://google.github.io/flatbuffers/)

---

**Last updated**: 2026-03-03
**Version**: 1.0.0
