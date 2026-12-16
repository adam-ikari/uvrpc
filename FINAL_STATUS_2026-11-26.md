# UVRPC Final Status — 2026-11-26

This file is the auditable summary of this round of work. Every conclusion gives its source (commit / CI run / file), with the evidence level stated separately.

## Release

- Latest official release: `v0.1.3` (release `UVRPC 0.1.3`), tag pointing to `f68e47b`.
- All historical tags are kept: `v0.1.0` → `v0.1.1` → `v0.1.2` → `v0.1.3`. Source: `git tag -l`, `gh release list`.
- Version source: `project(uvrpc VERSION 0.1.3 ...)` at `CMakeLists.txt:2`; the README badge points to `v0.1.3` as well.
- Release asset: `uvrpc-0.1.3-linux-x86_64.tar.gz`, sha256 `e16709ed0cc2356edb7e3db21aecf5876c5619d571320857b2d75a360bebe240`. The download matches the local build, and both static and shared linking smoke tests pass.
- ABI: the SONAME is still `libuvrpc.so.0`, compatible with every version since v0.1.0; only the versioned filename changes with VERSION (`libuvrpc.so.0.1.3`).

## Code and tests

- Current HEAD `3bc5d69` (`test(tcp_capacity): wait on events, not fixed turns or a 2s budget`); main is in sync with origin/main.
- Tag `v0.1.3` is 2 commits behind: the brain release record `f2ff40c` and the `tcp_capacity` test fix `3bc5d69`. Neither changes the library's wire format or ABI, so no separate release was cut.
- Full test suite: 207/207 pass (Release mimalloc, local `ctest`; evidence in the most recent local regression run).
- CI: all 11 jobs succeeded (run `45770171013`), including Release/Debug × ubuntu-22.04/latest, ASan, UBSan, fuzz, cppcheck, mimalloc, and the docs build. `tcp_capacity` passes in every job, in about 10.6 seconds.
- Benchmark workflow succeeded (run `45770170989`); docs deployment succeeded (run `45770170998`); the live site `/guide/benchmark` returns 200.

## Work completed this round (by theme)

1. **Performance and memory**: the deadline callback scan changed from sweeping all 65,536 slots every time to a live-deadline index, cutting a single TCP round trip by 63%; the default pending ring dropped from `1<<16` to `1<<10`, saving about 508 KiB of peak RSS with no latency difference. See brain `deadline-sweep-index`, `pending-ring-size-balance`.
2. **Comparison with gRPC**: added a C++ gRPC synchronous unary harness and a UVRPC blocking await harness; on CI UVRPC is about 5x lower latency and 6x lower RSS. **The comparison is informative data, not a gate** — external library behavior drifts with hardware/version/load, and should not decide whether this project's CI passes. See brain `grpc-comparison-benchmark` (including the reversal).
3. **Consistency fixes**: handler registration duplicate checks now lowercase the same way lookups do (fixing `echo`/`Echo` double registration silently taking over the route); 9 duplicated frame-building sites across the three socket transports were extracted into `src/uvbus_frame.h`; 15 bare `UVRPC_ERROR` returns were replaced with specific error codes; the final buffer for nested payloads is 8-byte aligned.
4. **CI gates**: performance baselines are produced only by the `Benchmark` workflow, and `ci.yml` no longer runs a duplicate ungated performance job; transport gates compare same-family ratios (cross-family ratios measure hardware and are not gated); a new CPU is recorded automatically rather than failing; the release asset gained a real linking smoke test (the old two-symbol `nm` check was not enough to prove the asset usable).
5. **Documentation**: the Chinese and English READMEs, the landing page, the benchmark guide, and design-philosophy (new section "Occam's razor: keep one copy of a repeated invariant") are in sync; every performance number carries a run ID and host, and local numbers are explicitly historical optimization evidence, not baselines.
6. **Test stability**: the `tcp_capacity` filler handshake wait changed from a fixed 20000 turns to a wall-clock budget plus event criterion, with the peer budget going from 2s to 10s; locally 5/5, interleaved 3/3, full suite 207/207, and all CI jobs pass.

## Known boundaries and open items

- **No gate on the gRPC comparison**: this is a deliberate decision, not a gap. Gates only guard quantities attributable to our own code.
- **Cross-family ratios are not gated**: `sameloop/tcp` ranges from 0.033 to 0.104 across CPUs, which measures hardware. When the whole socket family slows down together, same-family ratios cannot see it; that is the accepted cost of "measure the library, not the machine".
- **TLS / authentication / service discovery**: gateway-layer responsibility, explicitly a Non-goal (root page `background`, brain `tls-auth-deferred`).
- **Multi-threaded model / cross-language bindings / large payload channels**: explicitly Non-goals.
- **Local performance numbers**: on the 5800H dev machine at load 12–16, TCP is about 54 µs and UDP spread 2.2x; on CI with the same code TCP is 17 µs and spread 1.0x. Local data is diagnostic only and is not part of the baseline.
- **Verification level of the `tcp_capacity` fix**: eliminating the structural risk is verified (code + full test suite); "the fix works under high load" is inferred — both the old and new versions pass at load 12–16, and the original failure could not be reproduced reliably. The brain records these as two entries, decision + evidence.

## Where the evidence lives

- Release asset and notes: `https://github.com/adam-ikari/uvrpc/releases/tag/v0.1.3`
- CI run: `45770171013`; Benchmark run: `45770170989`; docs deployment: `45770170998`
- Project brain: `/home/gem/project/uvrpc/brain/` (29 pages, 6 root pages, `brain lint-links` passes)
- Reflection log: `/home/gem/project/chat/2-Areas/reflection/` (the three-question record for each delivery round)
