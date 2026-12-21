---
id: local-vs-ci-gates
title: "CI 的每个 job 对应的本地命令"
category: reference
status: active
tags: [ci, testing, build, valgrind, tsan]
created: "2026-12-21T16:01:24"
updated: "2026-12-21T23:34:44"
---

<!-- compiled_truth -->
## 结论

`.github/workflows/ci.yml` 的每个 job 都能在本地用一条命令复现（下表均在本机实跑过）。TSan 不在 CI 里，本地需要关闭 ASLR。

> Snapshot of 2026-12-21: `ci.yml` is authoritative. Nothing regenerates this page, so re-read the workflow when it changes.

## 对照

| CI job | 本地做法 |
|---|---|
| build-and-test (Debug/Release) | `cmake --build build -j && ctest --test-dir build` |
| debug-logging-build | `cmake -S . -B build-debuglog -DUVRPC_DEBUG_LOGGING=ON && cmake --build build-debuglog -j && ctest --test-dir build-debuglog` |
| memory-check (ASan) | `build-asan` + `ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-asan` |
| undefined-check (UBSan) | `build-ubsan` + ctest |
| tls / tls-asan / tls-ubsan | `build-tls*` + ctest（`-DUVRPC_ENABLE_TLS=ON`） |
| default-allocator | `-DUVRPC_ALLOCATOR_DEFAULT=system` |
| static-analysis | `cppcheck --enable=warning,performance,portability --inline-suppr --suppress=missingIncludeSystem -I include -I src -I generated -I deps/libuv/include -I deps/uthash/include -I deps/flatcc/include src/ include/` |
| mutation-control | `tests/run_mutation_control.sh` |
| fuzz | `clang -fsanitize=fuzzer,address,undefined ... fuzz/frame_decoder.c`（命令见 ci.yml 的 fuzz job） |
| docs | `docs/build-docs.sh` |
| benchmark workflow | `dist/bin/perf_benchmark` + `benchmark/check_baseline.py`（比例门） |
| （CI 无此 job）clang | `cmake -S . -B build-clang -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DUVRPC_BUILD_TESTS=ON && cmake --build build-clang -j && ctest --test-dir build-clang`（2026-12-21 实测 308/308；抓出过换行/GNU 宏/C++17 三处问题） |

## 注意

- 所有构建目录共享 `dist/`：切换配置前 `rm -f dist/lib/libuvrpc*`（见 [[one-dist-dir-many-configs]]）。
- **TSan 不是 CI job**。本地 `setarch $(uname -m) -R` 关闭 ASLR 后可运行；gtest 的构建期用例发现需要 `TEST_LAUNCHER`（已写进 tests/CMakeLists.txt）。
- gtest 二进制在 mimalloc 下跑 valgrind 会有大量 Mismatched free 误报：见 [[valgrind-gtest-mimalloc-noise]]。


## Timeline

- time: 2026-12-21T16:01:24
  kind: decision
  summary: "Created this page: CI 的每个 job 对应的本地命令"
  source: "2026-12-21 会话, .github/workflows/ci.yml 与实测"
  affects: [local-vs-ci-gates]

- time: 2026-12-21T16:01:24
  kind: decision
  summary: "ci.yml 的每个 job 都有本地等价命令；TSan 不在 CI 里，本地需 setarch -R"
  source: 2026-12-21
  affects: [local-vs-ci-gates]

- time: 2026-12-21T19:03:26
  kind: decision
  summary: "ci.yml 的每个 job 都有本地等价命令；本页是快照，以 ci.yml 为准"
  source: 2026-12-21
  affects: [local-vs-ci-gates]

- time: 2026-12-21T23:34:17
  kind: decision
  summary: "ci.yml 的每个 job 都有本地等价命令；clang 构建不在 CI 里但在本地跑过；本页是快照，以 ci.yml 为准"
  source: "2026-12-21 clang 构建"
  affects: [local-vs-ci-gates]

- time: 2026-12-21T23:34:44
  kind: decision
  summary: "ci.yml 的每个 job 都有本地等价命令；clang 构建不在 CI 里但在本地跑过；本页是快照，以 ci.yml 为准"
  source: "2026-12-21 clang 构建"
  affects: [local-vs-ci-gates]
