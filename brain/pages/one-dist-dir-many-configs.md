---
id: one-dist-dir-many-configs
title: "构建配置共用 dist/：换配置前必须清掉 lib 归档"
category: decision
status: active
tags: [build, ci, sanitizer, allocator]
created: "2026-10-17T18:22:39"
updated: "2026-12-16T13:15:41"
---

<!-- compiled_truth -->
## Constraint

**All** build directories in this repository (`bfin` / `bdbg` / `bfin_g` / `primasan` / `primub` …) share the same output directory: `dist/lib/` and `dist/bin/`. The library archives `dist/lib/libuvrpc.a` / `libuvrpc.so.0.1.0` / `libuvrpc_full.a` are **a single file** on the whole machine, and their content belongs to **the configuration that was built last**.

And the configuration differences are real and encoded in the archive:

- **The allocator is a configure-time option.** `UVRPC_ALLOCATOR_DEFAULT` defaults to `mimalloc`; on this machine `bfin` is `mimalloc` while `primasan` / `primub` are `system`. So `uvrpc_allocator.c.o` in the archive either references `mi_malloc` (and `uvrpc`'s PUBLIC link entries bring `libmimalloc` onto the link line) or references nothing at all — the latter has no mimalloc on the link line.
- **Sanitizer instrumentation gives objects undefined references** (`__asan_*` / `__ubsan_*`), which only the matching configuration's link line can satisfy.

## Failure mechanism: make's timestamp check crosses configurations

CMake/make only compares the timestamps of the archive against object files in **this build directory**. When the archive on disk is **newer** than this configuration's objects (because **another configuration** was just built), make decides the archive is up to date → **skips re-archiving** → this configuration's binaries link against **another configuration's archive**.

Two symptoms; the second is more dangerous:

- **Fails**: a `system` configuration picks up the mimalloc archive → `undefined reference to mi_malloc`; a non-instrumented configuration picks up an instrumented archive → `undefined reference to __ubsan_handle_*`.
- **Does not fail**: picking up in the opposite direction (instrumented configuration linking a non-instrumented archive, or any combination that "links") **succeeds**. So a round of "ASan all green" may actually have tested a different build. This round hit exactly that: the sanitizer round reported 188/188 green, and only afterwards did we find that the output directory held the mimalloc Release archive; that round's numbers were voided and rerun.

One more amplifier: within a single build, old targets whose **dependencies did not change** are not relinked and keep running the previous binary. So the symptom looks like "only the newly added target is broken", easily misjudged as a problem in the new code — when in fact it is the environment.

## Rule

**Before building any configuration, delete the library archives:**

```
rm -f dist/lib/libuvrpc.a dist/lib/libuvrpc.so.0.1.0 dist/lib/libuvrpc_full.a
cmake --build <build-dir> -j$(nproc)
```

Deleting the archive forces make to re-archive; the archive then becomes newer than the binaries, so **every binary that depends on it gets relinked** — that is the crucial step; recompiling objects without relinking binaries is not enough.

Release (`bfin`, mimalloc) is the reference build for valgrind and for external numbers, so returning to the reference after a sanitizer round also requires clean-then-build, otherwise the "Release binary" may not be mimalloc's at all.

## Evidence (2026-10-17)

- Built `bfin` (mimalloc) first, then `primasan`: the new target `tcp_capacity` failed to link with `undefined reference to mi_malloc`, pointing at `libuvrpc.a(uvrpc_allocator.c.o)`.
- After clearing the archive per the rule and rerunning: `primasan` / `primub` both built clean, 190/190 each.
- In the same batch, old targets such as `refusals` were not relinked (sources unchanged) and kept running the old binaries — exactly the source of the "only the new target is broken" illusion.

Related: [[build-distribution-breakage]] is the **repository-level** version of the same class of problem (a bare `dist/` in `.gitignore` silently truncates tracked paths); this page is the **local multi-configuration** version. What they share: **ownership of the output directory is not explicit**, and whoever writes last decides.


## Timeline

- time: 2026-10-17T18:22:39
  kind: decision
  summary: "Created this page: 构建配置共用 dist/：换配置前必须清掉 lib 归档"
  source: "2026-10-17 一轮里 primasan 链接失败 → 追到共用产物目录 + mimalloc/system 配置差异"
  affects: [one-dist-dir-many-configs]

- time: 2026-10-17T18:22:39
  kind: decision
  summary: "所有构建目录共用 dist/lib 与 dist/bin，而归档编码了配置差异（分配器 / sanitizer）；make 按时间戳跳过重新归档，于是某配置会静默链接到别的配置的库。规则：构建任何配置前先删 lib 归档。"
  source: "2026-10-17 实测 undefined reference to mi_malloc + sanitizer 轮次假绿"
  affects: [one-dist-dir-many-configs]

- time: 2026-12-16T13:15:41
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [one-dist-dir-many-configs]
