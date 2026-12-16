# Acceptance Scenario Suite Design

Date: 2026-09-30, Status: To be implemented

## Goal

Answer "can uvrpc really be used in production" with one command: run every scenario, and only all-green counts as usable.

## Location and responsibilities

`tests/acceptance/`, a standalone directory registered with ctest under the label `acceptance`.

`examples/` stays a pure demo and is left alone. The two have separate responsibilities: examples have already proven that demos rot (4 examples did not compile and nobody noticed),
so acceptance must not reuse examples, and examples cannot replace acceptance.

## Why "span invariance" rather than "it runs"

The existing 16 tests already confirm coverage of: each of the five transports' baseline, reconnection after a server restart, 5-client fan-out,
transport-first teardown, streaming, the registry contract, allocator ownership, DSL-generated code, and timeout sweeping.

These prove **existence** - each path works. They cannot find **two paths disagreeing**, and span problems are exactly disagreements.

So the core assertion is:

> Run the same application logic across all 5 transports and assert that observable behavior is identical.
> A transport should change only speed, not results.

## Confirmed span holes

`uvrpc_request_t::client_ctx` is a public field; the header says
"Client context for sending response (from UVBus)", but its actual type differs by transport:

|Transport|3rd argument (`client_ctx`)|
|---|---|
|TCP / IPC / INPROC / SAMELOOP|client handle|
|UDP|`sockaddr *`|

The framework is internally consistent (`uvrpc_server.c:451,486` uses `uvbus_send_to(..., req->client_ctx)`,
and each transport's `send_to` expects exactly what that transport stored), so **the library's own reply path is fine**.
The problem is the public field: the docs invite applications to use it, yet it is a different type on a different transport.
Code that replies through it works on TCP and passes the wrong pointer on UDP.

The acceptance suite must pin this down: either unify the transports, or state explicitly in the header "do not use directly, reply only with
`uvrpc_request_send_response()`". **The latter is preferred** - forcing unification would need an abstraction in the transport layer, costing more than it gains.

## Scenario list

Only include scenarios that **existing tests do not cover and that are most fatal when broken**. Already-covered ones are not repeated.

### Group A - Protocol robustness (remote attack surface, zero existing tests)

Malformed data from a peer must not crash or read out of bounds. There is already a real precedent: among today's crash fixes,
one was a NULL `method` passed to `HASH_FIND_STR`, causing `strcmp(NULL)`, **remotely triggerable**.

|Scenario|Assertion|
|---|---|
|Truncated frame (length prefix larger than the actual payload)|No crash, return an error or ignore, no out-of-bounds read|
|Garbage bytes (not a frame of this protocol)|No crash|
|Empty method name|No crash (the old path with a NULL `HASH_FIND_STR` key)|
|Forged oversized length prefix (claims 1GB, sends 10 bytes)|No oversized buffer allocated|
|Half a header|No crash|

### Group B - Backpressure and rate limiting (docs claim three lock-free rejections, zero tests)

The three error codes `RATE_LIMITED` / `CALLBACK_LIMIT` / `TRANSPORT_BUSY` are distinguishable, which is better than most libraries,
but no test locks that in. Slot leaks are the most insidious bugs.

|Scenario|Assertion|
|---|---|
|Concurrency quota exhausted|Returns `RATE_LIMITED` and sends not a single frame|
|Route slot occupied|Returns `CALLBACK_LIMIT`|
|Transport write queue full|Returns `TRANSPORT_BUSY`|
|**Slots returned after recovery**|After timeout/failure the quota count is back to zero and new calls can be made|

### Group C - In-flight lifetime (the real shape of UAF)

The existing `test_transport_lifetime` only tests **sequential teardown**, not **teardown while in flight** - and the latter is the real shape of UAF.

|Scenario|Assertion|
|---|---|
|`uvrpc_client_free` while a request is in flight|No UAF (covered by the ASan job)|
|`uvrpc_server_free` while a request is in flight|No UAF|
|Release the registry while a request is in flight|No UAF|

### Group D - Payload boundaries (thresholds are only worth testing when clearly defined)

Default 64KB, hard limit 1MB.

|Scenario|Assertion|
|---|---|
|Zero-length payload|Round trip works|
|Variable-length sequence (0 to 1MB increasing)|Result bytes match the input|
|Just over the 64KB default limit|Behavior matches the claim|
|Near the 1MB hard limit|Behavior matches the claim|

### Group E - Failure modes (real systems always hit these)

|Scenario|Assertion|
|---|---|
|connect when the server is not running|Returns an error instead of hanging|
|Unknown method|Returns a distinguishable error|
|Peer closes mid-way|No crash, pending set converges correctly|

### Group F - Span invariance (core)

The same application logic run once per transport, **comparing results across transports**, rather than asserting success separately.

|Assertion|What it catches|
|---|---|
|Reply via `uvrpc_request_send_response()`, identical across five transports|The `client_ctx` type divergence|
|Server `send` and `broadcast` semantics identical across five transports|The SAMELOOP segfault fixed today|
|Error codes map to the same failure on all five transports|Classification differences in backpressure/disconnect|
|Server sees the same bytes for the same payload on all five transports|Encoding/framing differences|

**The UDP cell is the exception**, and it must be: UDP drops packets by nature, which is not a bug. So that cell asserts
**"packet loss must not silently consume shared resources"** - while responses keep being lost, slots must be returned by timeout
rather than accumulating into `RATE_LIMITED`. (`tests/call_timeout_test.c` already covers the mechanism part of this cell.)

## Harness contract

`acceptance/harness.h` provides:

- server/client construction (including registry), with a uniform construction order
- handler registration
- assertion macros that print **expected vs actual** on failure
- a **watchdog**: every case is forced to have a timeout, so nothing can hang
- uniform teardown

The watchdog is not optional. Today `test_transport_lifetime` spun for a long time and still printed OK -
a test without a timeout is not a test.

## Pass criteria

- Every case prints "expected X, actual Y" on failure and exits non-zero
- **No case may hang**; a watchdog timeout is a failure
- `ctest -L acceptance` gives the overall verdict in one command
- The existing CI default-allocator and custom-allocator jobs cover it automatically
  (**Correction, 2026-10-28**: the custom-allocator job was removed together with the pluggable allocator the day before this design landed (`cb7a60b`),
  so coverage is narrower than written here; the suite today is covered by the full `ctest` of four jobs: the build-and-test matrix, memory-check, undefined-check,
  and default-allocator.)

## Explicitly out of scope

- No benchmarks (they belong in `benchmark/`)
- No rewriting existing tests
- No table-driven cartesian product - "one file per scenario" is chosen, readability and debuggability matter more
- No fixing the `client_ctx` type divergence itself - this suite only exposes it; whether to fix it is the next decision
