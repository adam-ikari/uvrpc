# E2E Tests

End-to-end tests: a real server and a real client over a real loop.

## Running

The tests are registered with CTest, so run them from a configured build:

```bash
ctest --test-dir build -R 'stream_e2e|transport_lifetime' --output-on-failure
```

Or run one binary directly after a build:

```bash
./dist/bin/test_stream_e2e
./dist/bin/test_transport_lifetime
```

## What they cover

- `test_stream_e2e` (INPROC): one request answered by several response frames --
  intermediate `ResponseMore` chunks and then a final response; concurrent
  streams; a plain single-response call. Streaming over the socket transports
  is covered by `stream_transports` in `tests/acceptance`.
- `test_transport_lifetime`: freeing the server transport before its connected
  client -- the ordering that used to be a use-after-free -- on INPROC,
  SAMELOOP, TCP and IPC, and requiring the loop to close cleanly. Its
  `_memcheck` CTest variant runs it under valgrind.
