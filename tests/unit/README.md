# Unit Tests

Unit tests for UVRPC components, built as two GoogleTest binaries from this
directory.

## Running

The tests are registered with CTest:

```bash
ctest --test-dir build --output-on-failure                     # the whole suite
ctest --test-dir build -R '^Promises\.' --output-on-failure     # one gtest suite
```

GoogleTest cases are registered individually as `Suite.Case`, so filter on
those names -- the target names `uvrpc_tests` / `uvrpc_integration_tests` match
no test.

Or run a binary directly after a build:

```bash
./dist/bin/uvrpc_tests                  # no libuv needed
./dist/bin/uvrpc_integration_tests      # needs a loop
./dist/bin/uvrpc_tests --gtest_filter='MsgIDTest.*'
```

## What lives where

- `uvrpc_tests` (no libuv): allocator, flatbuffers, msgid, client, server,
  config, strerror.
- `uvrpc_integration_tests` (needs libuv): async combinators and the scheduler,
  primitives (promise, semaphore, waitgroup), retry, uvbus, contexts, client
  concurrency / guards / retry, server stats and response.

The boundary value suites are described in `BOUNDARY_TEST_README.md`.
