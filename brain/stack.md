---
slug: stack
title: Tech stack
role: tech-stack choices
updated: "2026-12-16T13:38:53"
---

# Tech stack

## Technology choices

| domain | candidates | decision | rationale |
|---|---|---|---|
| Event loop / I/O | nanomsg → ZeroMQ(uvzmq) → NNG task thread → **native libuv** | **libuv** | The first three bring their own thread model, which conflicts with the zero-thread rule; libuv keeps all I/O in callbacks on a single loop |
| Serialization | msgpack(mpack) → **FlatCC (FlatBuffers)** | **FlatCC** | Zero-copy deserialization, native C, strongly typed; replacing msgpack keeps the handler semantics of "access the raw bytes directly" |
| Transport implementation | direct libuv sockets (`uv_tcp`/`uv_udp`/`uv_pipe`) | **5 peer vtable drivers**: tcp / udp / ipc / inproc / sameloop | One `uvbus` contract, switching protocol only changes the address prefix; SAMELOOP is a dedicated vtable fast path built to match INPROC latency |
| Endpoint registry | global hash + `pthread_rwlock` → global linked list → **`loop->data` per-loop registry** | **per-loop registry** (magic tag + refcount) | Removes the only lock violation and global state; under the single-thread model a per-loop registry is race-free by construction |
| Client callback routing | uthash → **ring buffer array** | **ring buffer**, `idx = msgid & (N-1)` | Works because msgids are generated sequentially: fixed pointer array (8B per slot) + 24B entries, bit-and instead of modulo, no hash buckets. ~~24B vs 80B per entry, 83% saved~~ was once wrong (entries were once 208B); after dead fields were cut on 2026-09-29 it is back to 24B, see [[ring-buffer-over-uthash]] |
| Concurrency control | global lock / atomic counters → **fail-fast three-layer rejection** | **backpressure, lock-free rate limiting** | Quota (`max_concurrent`, checked for single calls and batches), slots (`CALLBACK_LIMIT`) and transport (`BUFFER_FULL`) are three decoupled layers; when full, an error returns immediately and the caller backs off. See [[pending-buffer-as-concurrency-control]] |
| Tunables | once performance_mode / pool_size / timeout_ms / pump_interval / batching_* | **only the four that actually take effect**: max_concurrent, max_pending_callbacks, max_clients, msgid_offset | On 2026-09-29 the write-only switches and their setters were removed: a knob that does nothing is worse than no knob, because it makes users believe they are tuning |
| Memory allocator | system / mimalloc | **mimalloc by default** (`-DUVRPC_ALLOCATOR_DEFAULT=system` to switch) | Dispatch is a **compile-time `#if UVRPC_DEFAULT_ALLOCATOR`**, holding no runtime global. The third option `custom` and runtime pluggability were removed in `687418f`: runtime pluggability needs a file-scope function table, and "zero mutable globals" is a rule here, not a preference. Note flatcc buffers still use flatcc's own allocator (see Open items #8) |
| Build system | Makefile → **CMake** | **CMake ≥ 3.15, `CMAKE_C_STANDARD 99`** | Unified targets, schema→flatcc custom command, output fixed to `dist/bin` `dist/lib`; `uvrpc_merged` packs libuv/flatcc/mimalloc into one static library |
| Unit tests | hand-written asserts → **GTest (C++)** | **GTest** + standalone C integration/e2e tests | The library stays C99; tests get parameterization and assertions from C++ |
| Code generation | hand-written stubs → **Python + Jinja2 + bundled FlatCC** | **`tools/uvrpcc.py` (`uvrpcc`)** | DSL = FlatBuffers table + `rpc_service Name { M(Req):Res; }`; per service it emits api.h / server_stub.c / client.c / rpc_common.{h,c}, and the handles remain the generic `uvrpc_server_t`/`uvrpc_client_t` with no opaque wrapper |
| Dependency distribution | system packages → **vendored git submodules** | **5 entries in `.gitmodules`**: libuv, flatcc, mimalloc, uthash, gtest | Reproducible builds; CI additionally apt-installs `libuv1-dev`, and flatcc has no system package so it must be built from source |
| Documentation | plain Markdown → Markdown + Doxygen + **VitePress** | **VitePress site** (EN + `/zh/`), Doxygen generated locally on demand | Deployed to GitHub Pages, `deploy-docs.yml` uses `npm ci`. Most pages under `/zh/` are symlinks to the same-named files at the root, so "English" pages actually carry Chinese text. Build output is never committed (`docs/node_modules`, `docs/doxygen` are untracked) |
| CI | none → **3 GitHub Actions workflows** | `ci.yml` (5 jobs), `benchmark.yml`, `deploy-docs.yml` | warning gate + ASan + ctest + cppcheck + performance regression all gate together |
| Packaging metadata | — | `pyproject.toml` (setuptools + `[tool.uv]`) | Only distributes the Python-side codegen tool; the library itself is a C static library |

## Decision mindmap

```mermaid
graph LR
  Z[Zero threads, locks, globals] --> L[Event loop]
  L --> C1[nanomsg]
  L --> C2[ZeroMQ+msgpack]
  L --> C3[NNG]
  L --> P1[libuv ✔]
  Z --> SER[Serialization]
  SER --> C4[mpack msgpack]
  SER --> P2[FlatCC ✔]
  Z --> REG[Registry]
  REG --> C5[global hash + rwlock]
  REG --> C6[global linked list]
  REG --> P3[loop->data ✔]
  Z --> RT[Callback routing]
  RT --> C7[uthash]
  RT --> P4[ring buffer ✔]
  Z --> CC[Concurrency control]
  CC --> C8[global lock]
  CC --> C9[atomic counters]
  CC --> P5[backpressure error ✔]

  P1 --> D[uvbus vtable transport abstraction]
  P2 --> D
  P3 --> D
  D --> R[uvrpc semantics layer]
  P4 --> R
  P5 --> R
```

The full decision trail is in [[uvrpc-tech-stack-lineage]], [[uvbus-transport-abstraction]], [[loop-data-registry-over-global-hash]], [[ring-buffer-over-uthash]], [[pending-buffer-as-concurrency-control]], [[zero-threads-locks-globals]].

## Open items

The build/distribution consistency problems were handled in **slice 1, 2026-09-28**; the root cause and the fix contract are in [[build-distribution-breakage]]:

1. ~~`pyproject.toml` console entry broken~~ — **fixed**: `uvrpc-gen = "uvrpcc:main"`, jinja2 is now a hard dependency, templates/flatcc got an installed-layout fallback path.
2. ~~Submodules not initialized / `deps/mimalloc` missing~~ — **fixed**: the mimalloc gitlink restored to `8ff03b63`; the old libuv/flatcc gitlinks pointed at upstream commits that do not exist and were re-pinned to v1.47.0 / v0.6.1.
3. ~~Scripts referenced by the docs missing~~ — **restored**: `scripts/setup_deps.sh` (rewritten, vendored artifacts uniformly -fPIC), `build.sh`, `tools/GENERATOR_QUICK.md`, `LICENSE` (MIT, attribution carried over from pyproject, pending maintainer confirmation).
4. ~~CI inconsistent with the default build configuration~~ — **fixed**: every CI job runs setup_deps.sh first, and a default-allocator(mimalloc) build job was added. `cmake/Dependencies.cmake` had never been committed (bare `*.cmake` rule in .gitignore); an exception was added and it is committed.
5. ~~**No git tag**~~ **handled (first on 2026-10-06, re-cut 2026-11-09)**: the `v0.1.0` tag and GitHub release exist, and the README badge points to `releases/tag/v0.1.0`. On 2026-11-09 the tag moved from `db6d59a` to `9b5fe96` and the assets were repacked from a clean mimalloc build of HEAD. See item 4 on the `roadmap` root page and [[build-distribution-breakage]].
6. ~~5 committed binaries left at the repo root~~ — **deleted** (`scenario_1..5_*`, plus a gitignore rule).
7. ~~**Docs and code contradict each other on `loop->data`**~~ — **fixed (slice 2, 2026-09-29)**: six page groups (design philosophy, architecture, single-thread model, build & install, quick start, generated API) were rewritten to the state described in [[loop-data-registry-over-global-hash]].
8. ~~Codec buffers and allocator inconsistent~~ — **the contract remains, the gate is gone (verified 2026-10-28)**: the contract says "flatcc owns the output of `uvrpc_encode_*()`, it may only be released with `free()`", and `uvrpc_free_encoded()` covers all 17 release sites. The `tests/allocator_ownership_test.c` and CI `custom-allocator` job guarding it were genuinely added on 2026-09-29 (`b139f82`); two days later `687418f` removed the pluggable allocator on "zero mutable globals" grounds, and `cb7a60b` dropped that job, stating in the commit message and `docs/architecture/integration.md` that this is a coverage regression — only a pool that frees only pointers it issued can expose a cross-heap free, and mimalloc is no substitute. The test file and its unreachable registration block (`CMakeLists.txt` raises `FATAL_ERROR` for `-DUVRPC_ALLOCATOR_DEFAULT=custom`) survived until 2026-10-28, when they were deleted: it was a test that could never fail. The contract is now **held by structure alone** (every internal release site goes through `uvrpc_free_encoded()`); runtime observation is infeasible — under mimalloc, `mi_free(malloc(64))` was measured to return silently, neither crashing nor reporting. Rationale in [[minimal-rpcframe-schema]].
9. ~~**Docs site cannot build from a clean clone**~~ — **fixed (2026-09-29)**: `docs/node_modules` removed from version control (its `dist/` payload was never committed) and the existing `.gitignore` rule took effect; `docs/doxygen/` (579 stale HTML files) was deleted and ignored too, `docs/Doxyfile` kept for on-demand generation.
10. ~~examples/README.md indexed examples that do not exist~~ — **fixed (2026-09-29)**: rewritten against the real build outputs as a categorized list, with the 22 source files that have no build target listed separately with the reason.
11. ~~**Performance baseline taken from a dev machine instead of CI**~~ — **fixed (2026-09-29)**: the old table's ~4.9 µs / ~205,000 req/s was about twice off from the real value of the same build, and had spread to 9 files. All now use measurements from the `Benchmark` workflow on CI runners; measurement caveats in [[uv-run-once-benchmark-methodology]].
12. ~~UDP semantics in the benchmark~~ — **fixed (2026-09-29)**: no retransmission was added; instead it is documented honestly: when running udp, printing packet loss to stderr aborts the run rather than lowering throughput, and the 7 UDP rows in the reference table say "local loopback only".
13. ~~**The output of `tools/uvrpcc.py`**~~ **✅ done (2026-09-30, verified 2026-11-09)**: the generator no longer crashes and type names follow flatcc 0.6 namespace rules; the DSL output of `log_service.fbs` is produced by `uvrpc_dsl_generate` at `CMakeLists.txt:331`, and the two demos are registered into the main build via `CMakeLists.txt:435-460`. `examples/log_service_demo.c` was aligned with the library API in `69251a3` (switched to flatcc reader decoding and dispatch) and `dbeb9ab`; the default build now produces `dist/bin/log_service_demo`, measured to run through `=== Demo Complete ===` with exit code 0. Closed together with "22 source files without a build target" from slice 9.
14. ~~**`loop->data` as the registry mount point**~~ — **resolved (2026-09-30)**: the registry is now created by the caller and passed in, and the framework no longer touches the user's loop. It started because the magic guard has to dereference a user pointer, while libuv 1.47's `uv_loop_init()` deliberately preserves that field: with `uv_loop_t loop;` (the form the official docs show), about **20%** of runs segfaulted on read. The new contract is `uvbus_loop_registry_new()` + `uvrpc_config_set_loop_registry()`, detailed in [[loop-data-registry-over-global-hash]].

15. ~~**Acceptance scenario suite**~~ **✅ implemented (designed 2026-09-30 → fully landed 2026-10-09)**: 7 scenarios under `tests/acceptance/`, all registered in ctest with the `acceptance` label — `span_invariance` (span invariance across five transports), `protocol_robustness` (remote attack surface for malformed frames), `backpressure` (three-layer lock-free rejection + slot return), `inflight_lifetime` (release while in flight), `payload_bounds` (payload bounds pinned per transport), `failure_modes` (unknown method must not masquerade as success), `await_span` (cross-transport semantics of blocking await, added 2026-10-09). `ctest -L acceptance` gives the overall verdict in one command. Design draft: `docs/superpowers/specs/2026-09-30-acceptance-scenarios-design.md`; its proposed shared `acceptance/harness.h` was **not adopted** — each scenario carries its own checks and watchdog instead, preferring "one file per scenario, runnable and debuggable alone" over deduplication.
16. **`src/uvrpc_async.c` and `src/uvrpc_primitives.c` once had zero tests** — **✅ covered (2026-10-09)**: together about 1650 lines of public API that had never appeared in `tests/`, relying on `examples/` which assert nothing. The audit found and fixed 9 defects, three of them semantic: await **never returned** on any transport holding a socket handle (it used `UV_RUN_DEFAULT`, the very anti-pattern this project wrote down itself); `longjmp` bypassed the transport layer's `uvrpc_free(buf->base)`, **leaking the 64 KB read buffer on every socket await**; `uvrpc_promise_wait()` **returned `UVRPC_OK`** for a promise that never settles. Also `race()` use-after-free on every loser, `ctx_free` releasing still-armed timers, two stack timers closed late, etc. Added `tests/unit/test_primitives.cpp` (17 cases) and `tests/acceptance/await_span.c`. Details in [[blocking-await-runs-the-loop-inline]].
