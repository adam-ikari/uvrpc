---
id: zero-threads-locks-globals
title: "零线程、零锁、零可变全局：贯穿全项目的第一约束"
category: concept
status: active
tags: [constraint, concurrency, architecture]
created: "2026-09-28T17:08:01"
updated: "2026-12-16T13:30:58"
---

<!-- compiled_truth -->
## The rule (accurate version)

The first constraint is "zero threads / zero locks / **zero mutable** globals" — note *mutable* globals, not *any* globals.
The wording at lines 125-153 of `docs/guide/design-philosophy.md` is looser (it says "zero global variables" and lists the INPROC global endpoint table as a legitimate exception),
which does not match the code; see below.

## Measured conclusions (2026-09-29; library scope = src/ + include/, all 19 .c files)

- **Zero threads**: `pthread_create` / `uv_thread_*` / `std::thread` / `uv_queue_work` / TLS / `signal|sigaction` **all zero hits**.
  Even libuv's own worker thread pool is never triggered (no queue_work / fs_*).
- **Zero locks**: `pthread_mutex|spin|rwlock|cond`, `uv_mutex|uv_sem|uv_key`, `atomic_*|_Atomic`, `sem_*`, `volatile` **all zero hits**.
- **Zero mutable globals = holds, and provably so**: decided via the symbol table, not by grepping and guessing.
  `nm libuvrpc.a` shows only 5 local data symbols across the library, all `*_vtable`;
  `objdump -t` puts them in **`.data.rel.ro.local`** — i.e. `static const`, read-only after relocation
  (under a PIE build, const data holding function pointers also lands in `.data.rel.ro`, which is why `nm` labels them `d`; **that does not mean mutable**).
  So truly mutable file-scope globals **= 0**.

## No exceptions: the old exception was removed root and branch (2026-10-01, `687418f`)

`g_custom_allocator` in `src/uvrpc_allocator.c` (the function-pointer table for a pluggable allocator) was once the library's
only mutable file-scope variable, isolated by `#if UVRPC_DEFAULT_ALLOCATOR == UVRPC_ALLOCATOR_CUSTOM` and recorded at the time as "a documented layered exception". **That exception no longer exists**: the whole CUSTOM path was deleted together with
`UVRPC_ALLOCATOR_CUSTOM` and `uvrpc_custom_allocator_t`, rather than hidden behind conditional compilation.
The reason was not "it is harmful" but that under a strict reading of "zero mutable globals", an exception serving one unused capability does not hold: a runtime-pluggable allocator inevitably needs a global function-pointer table (otherwise the context would have to be threaded through every allocation call),
so one of the two had to go, and the capability was the one deleted. The allocator therefore has only the compile-time values `system` / `mimalloc`, with zero runtime allocator state.

The same commit removed `done.0` (a one-shot guard in `ignore_sigpipe_once()`): `signal()` is idempotent,
and in a single thread the guard has no correctness value.

The guard changed from "read the source" to "read the build artifacts": `tests/acceptance/no_globals.c` uses `objdump -t` to decide
whether symbols land in `.data`/`.bss` (`.rodata` and `.data.rel.ro*` count as read-only, and the 5 transport vtables are in the latter),
so macros, `#ifdef`s, or a declaration that never became storage cannot fool it. **Criterion (one this test tripped over itself):
any test checking a constraint must first prove it fails when the constraint is violated** — it initially reported PASS on violating code,
because `$<TARGET_OBJECTS:uvrpc>` expanded into a single semicolon-joined argument treated as one path, and objdump silently returns nothing for a non-existent
file, so "no symbols" was judged a pass. Negative control: adding `static int done` back to `uvbus.c` makes the test fail correctly.

The same criterion applies to the gate this page once cited: `tests/allocator_ownership_test.c` registered under
`if(UVRPC_ALLOCATOR_DEFAULT STREQUAL "custom")`, a condition unreachable after CUSTOM's removal (the top-level
`CMakeLists.txt:49` raises FATAL_ERROR for `custom`); its `pool_alloc/pool_free` were never registered by any entry point, and under the narrowed contract `uvrpc_allocator_init()` could not install an allocator anyway — a check that cannot fail. It was deleted on 2026-10-29 along with its unreachable registration.

## Measurements of the other principles in the same batch

- **Loop injection (#5) holds**: `uvasync_context_create(loop)` is the injected path (`owns_loop=0`);
  `uvasync_context_create_new()`, which creates its own loop (`owns_loop=1`), is explicit opt-in, and `uv_loop_init` starts no threads.
- **Zero copy (#3) holds**: the only `memcpy` on the inproc/sameloop send path is `uvbus_transport_inproc.c:140` copying the **client pointer array**
  (for safe iteration during broadcast); the payload is still passed by pointer.
- **Unified transport abstraction (#7) holds**: 5 drivers share one `uvbus_transport_vtable_t`, despatched const.
- **Minimalism / zero redundancy (#1) was once violated and is fixed**: a whole layer of pre-uvbus dead code existed (`src/uv_transport.c`,
  `src/uv_transport_tcp.c`, `include/uv_transport.h`, `src/uv_frame.c`, `include/uv_frame.h`,
  `src/uvrpc_khash.h`) — referenced by nothing but each other, included in no CMakeLists, and `uv_transport.h` even declared unimplemented
  udp/ipc/inproc constructors. Deleted on 2026-09-29; afterwards `src/*.c` and `UVRPC_SOURCES` reconcile exactly, 19:19 instead of 22≠19.

## INPROC global endpoint table: stale documentation (to be fixed in slice 2)

`design-philosophy.md:144-153` claims "INPROC is the only transport that uses a global variable, through the global endpoint table `g_endpoint_list`".
**`g_endpoint_list` no longer exists in the code** — endpoint lookup now goes through `inproc_find_endpoint(uvbus_loop_registry_t* reg, …)`,
with the state on the per-loop registry (see [[loop-data-registry-over-global-hash]]). The implementation is thus more compliant than the philosophy doc.


## Timeline

- time: 2026-09-28T17:08:01
  kind: decision
  summary: "Created this page: 零线程、零锁、零可变全局：贯穿全项目的第一约束"
  source: "git 证据链 7c72b6d / ecff4de / 4fe8b67 + CLAUDE.md 与 PRODUCTION_ITERATION_2026-07-13.md"
  affects: [zero-threads-locks-globals]

- time: 2026-09-28T17:08:01
  kind: decision
  summary: "7c72b6d (2026-07-24) 消除库内最后一批 file-scope 可变全局；分配器分发改为编译期宏"
  source: git 7c72b6d
  affects: [zero-threads-locks-globals, loop-data-registry-over-global-hash]

- time: 2026-09-28T17:08:01
  kind: decision
  summary: "ecff4de (2026-06-07) primitives/uvasync 删除全局 mutex、atomics、volatile 与 usleep 轮询"
  source: git ecff4de
  affects: [zero-threads-locks-globals]

- time: 2026-09-29T00:13:07
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "2026-09-29 设计哲学评审：符号表法 + 源码法双路实测 src/ include/"
  affects: [zero-threads-locks-globals]

- time: 2026-10-01T15:10:28
  kind: reversal
  summary: "零可变全局从「有例外」改为「无条件」，已达成并加守护测试（2026-10-01）。原先存在两个例外：(1) g_custom_allocator —— 可插拔自定义分配器的函数指针表，仅在 CUSTOM 构建存在，被 uvrpc_allocator_init() 运行时写入；(2) done.0 —— 我自己今天在 ignore_sigpipe_once() 里加的一次性守卫。用户明确：零全局要严格遵守，「唯一的全局变量」这个例外不成立。处理：删除整个 CUSTOM 路径（不是用条件编译藏起来）—— 它没有任何使用者、测试或 CI 覆盖，allocator_ownership_test.c 虽注册了池分配器但跑在 system 构建里、请求被拒绝、从未生效。uvrpc_allocator_init() 签名收窄为只收类型。done.0 直接删除：signal() 幂等，单线程下守卫无正确性价值，省一次 syscall 而非引入全局。新增 tests/acceptance/no_globals.c 守护测试：读编译后的目标文件（$<TARGET_OBJECTS:uvrpc>），用 objdump 判定符号是否落在 .data/.bss；.data.rel.ro* 与 .rodata 视为只读（5 个传输 vtable 就在 .data.rel.ro.local，重定位后只读）。这个测试本身踩了两个坑，都靠负控制抓出来：(a) 抓不住违规比没有检查更糟 —— 最初它对违规代码报 PASS，因为 $<TARGET_OBJECTS:uvrpc> 展开成分号连接的单个参数被当成一个路径，且 objdump 对不存在的文件静默返回空导致「无符号」也被判通过；现在按分号拆分并要求每个目标必须产出符号表。(b) 解析格式错 —— objdump -t 字段是 地址 标志 O 段名 大小 名称，我最初把段名当十六进制大小解析。负控制验证：把 static int done 加回 uvbus.c，测试正确报 done.0 (4 bytes) is in .bss 并失败。判据：任何检查约束的测试，都必须先证明它在约束被破坏时会失败。"
  source: "nm/objdump 扫描 uvrpc 目标文件；负控制两次失败后通过（2026-10-01）"
  affects: [zero-threads-locks-globals]

- time: 2026-10-01T15:35:22
  kind: reversal
  summary: "删除 CUSTOM 分配器时判断失误：它并非「没有使用者」（2026-10-01）。我只 grep 了 uvrpc_allocator_init / UVRPC_ALLOCATOR_CUSTOM / uvrpc_custom_allocator_t，而 CI 里那个 job 传的是 CMake 字符串 custom，所以没被匹配到 —— 删掉能力后 CI 的 Custom allocator build 在配置阶段直接失败。**判据：删除一个能力之前，要找的是「谁依赖它」，不是「谁调用了它的符号」——构建配置、CI 任务、文档示例都是使用者，符号搜索看不到它们**。**更正（次日）**：我随后声称「删掉它损失了跨堆释放检测，是真实的覆盖率下降」，这个结论是错的，现已收回。查证：库内 231 个 uvrpc_free() 调用点与 97 个 uvrpc_alloc() 分配点，两个方向的违规都是 0 处；生成代码、测试、示例均正确；uvrpc_encode_*() 不是公开 API（在 src/ 而非 include/），风险封闭在仓库内。**没有任何已知缺陷需要那个 job 守护**，所以删除没有付出实际代价，也没有该补的检测机制。补充实测：跨堆释放是静默的 —— mimalloc 构建下 mi_free() 作用在 malloc() 指针上不报错、退出码 0，这类错误只能靠人守。**判据补充：说某项删除「有代价」之前，要先证明代价存在**；我因为那个 job 的注释写得很可信，就直接采信了，没去数违规次数。"
  source: "CI 配置阶段失败：CMakeLists.txt:49 Invalid allocator type（2026-10-01）"
  affects: [zero-threads-locks-globals]

- time: 2026-10-04T13:38:21
  kind: reversal
  summary: "UBSan 一轮就挖出 6 个测试失败的未定义行为（2026-10-02）。此前 CI 只有 ASan，而 ASan 不看 UB。根因一：sameloop_client_t 声明 __attribute__((aligned(64)))（缓存行对齐，意图避免伪共享），但用 uvrpc_alloc 分配 —— malloc/mi_malloc 只保证 16 字节对齐，于是每次成员访问都是 UB；x86 容忍错位访问所以隐形，严格对齐架构同一份代码直接崩。判断：删属性而非兑现它。理由：避免伪共享需要两个核并发写同一条缓存行，而这个库零线程（zero threads 是文档约束），不可能并发写；结构体只有 5 个指针、8 字节自然对齐，malloc 本来就给。判据：对齐属性如果分配器不保证就不成立，且零线程下伪共享是线程化心智带进来的假设。根因二：loop_registry_test 把栈上 int 的地址强转成 registry 类型，is_valid 读 reg->magic 时该地址不满足 8 字节对齐 —— 读取本身是 UB，不是被测代码的错；改成 uint64_t token。CI 新增 undefined-check job，用 -fno-sanitize-recover=all（UB 直接 abort，否则测试会在底下刷错误的同时通过）。TSan 跳过：零线程无数据竞争可查。判据：除了内存安全（ASan）还须覆盖未定义行为，且 sanitizer 必须 fail-fast。"
  source: "UBSan 首跑 6 失败；aligned(64) 结构体未对齐（2026-10-02）"
  affects: [zero-threads-locks-globals]

- time: 2026-10-09T01:11:41
  kind: evidence
  summary: "阻塞式 await 改为内联跑 loop + uv_stop，移除 setjmp/longjmp：longjmp 曾绕过传输层的 uvrpc_free(buf->base)，每次 socket await 泄漏 64 KB 读缓冲。零可变全局约束未受影响（未引入 file-scope 可变变量）"
  source: "src/uvrpc_async.c, 2026-10-09"
  affects: [blocking-await-runs-the-loop-inline]

- time: 2026-10-29T20:18:43
  kind: decision
  summary: "compiled_truth 还停留在「零可变全局有一个已文档化的例外（g_custom_allocator）」，而它自己的 timeline 记录该例外于 2026-10-01 连根删除 —— 真相与时间线矛盾了两个多月，读页面的人会以为还能实现 uvrpc_custom_allocator_t。改写为「无例外」：删除理由（运行期可插拔必然要一张全局表）、no_globals.c 的编译产物判据与「检查约束的测试必须先证明破坏时会失败」，并记下 allocator_ownership_test.c 作为同一条判据下的残骸已于 2026-10-29 删除。"
  source: "2026-10-29 校对：CMakeLists.txt:49 拒绝 custom、687418f、tests/CMakeLists.txt 不可达分支"
  affects: [zero-threads-locks-globals]

- time: 2026-12-16T13:30:58
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [zero-threads-locks-globals]
