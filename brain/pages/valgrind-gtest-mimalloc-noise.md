---
id: valgrind-gtest-mimalloc-noise
title: "valgrind 跑 mimalloc 链接的 gtest 二进制会报大量 Mismatched free"
category: concept
status: active
tags: [valgrind, gtest, mimalloc, testing]
created: "2026-12-20T16:56:30"
updated: "2026-12-20T22:02:47"
---

<!-- compiled_truth -->
## 结论

对链接了 **mimalloc** 的 gtest 二进制跑 valgrind，会报大量
`Mismatched free() / delete / delete []`。这是 mimalloc 全局接管 `free`
之后，libstdc++ 内部 `operator new[]` / `operator delete[]` 的配对在
valgrind 看来变成 new[]/free 不匹配，**不是项目缺陷**。

## 证据（2026-12-20）

- `uvrpc_tests`（Release, mimalloc）：valgrind rc=9，76 条 Mismatched，
  **0 条 Invalid read/write**，无 definite leak。
- 最小对照：gtest + mimalloc → 64 条 Mismatched；同一程序不链接 mimalloc → 0 条。
- 仅有 `std::stringstream` + mimalloc（无 gtest）→ 0 条；需要 gtest 的静态
  初始化才触发。

## 实践

- 要用 valgrind 检查 C++ 测试二进制，先建 system allocator 配置
  （`-DUVRPC_ALLOCATOR_DEFAULT=system`），或者写 suppression。
- 项目的 memcheck ctest 集合刻意只选 C acceptance 测试，正是避开这类噪声；
  不要把 gtest 二进制加进 memcheck 集合。


## Timeline

- time: 2026-12-20T16:56:30
  kind: decision
  summary: "Created this page: valgrind 跑 mimalloc 链接的 gtest 二进制会报大量 Mismatched free"
  source: "2026-12-20 uvrpc_tests valgrind + 最小对照"
  affects: [valgrind-gtest-mimalloc-noise]

- time: 2026-12-20T16:56:30
  kind: decision
  summary: "mimalloc 接管 free 后 valgrind 误判 libstdc++ 的 new[]/delete[] 配对；不是项目缺陷，检查 C++ 测试时用 system allocator"
  source: "2026-12-20 对照实验"
  affects: [valgrind-gtest-mimalloc-noise]

- time: 2026-12-20T21:42:24
  kind: evidence
  summary: "2026-12-20 helgrind 在 multiloop_threads 上: mimalloc 构建报多处, 换 system allocator 后只剩 4 处, 且全部在 libuv (uv__hrtime / uv__kernel_version / uv__iou_init 的原子与缓存), 没有一处指向 uvrpc 代码。结论: helgrind 对 mimalloc 与 libuv 原子噪声大, 不能当作 uvrpc 的数据竞争证据; TSan 仍是唯一可靠工具(本机不可用)。"
  source: "valgrind --tool=helgrind tests/acceptance/multiloop_threads.c"
  affects: [valgrind-gtest-mimalloc-noise]

- time: 2026-12-20T22:02:47
  kind: note
  summary: "2026-12-20 TSan 在本机可运行: setarch $(uname -m) -R 关闭 ASLR 后不再报 unexpected memory mapping。multiloop_threads 在 TSan 下唯一的报告是 libuv uv_pipe 里 pipe2 的 fd 复用假阳性（写 fd 号的合成地址，不是内存），没有任何一处指向 uvrpc。gtest 二进制仍无法在 TSan 构建，因为 CMake 在构建期运行测试二进制做用例发现。"
  source: "setarch -R dist/bin/multiloop_threads (build-tsan)"
  affects: [valgrind-gtest-mimalloc-noise]
