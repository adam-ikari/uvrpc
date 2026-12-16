---
id: build-distribution-breakage
title: "构建分发断点的根因与依赖 pin 契约"
category: decision
status: active
tags: [build, ci, submodules]
created: "2026-09-28T16:50:36"
updated: "2026-12-16T12:44:50"
---

<!-- compiled_truth -->
## Root causes of the breakage (2026-09-28, slice 1)

After cloning uvrpc, nobody (CI included) could build it per the README. Four independent breakages:

1. **`cmake/Dependencies.cmake` was never committed** — `CMakeLists.txt` force-`include()`s it, but `.gitignore`'s bare `*.cmake` rule silently excluded it, and `git log --all -- cmake/` was empty. CI once reported "107/107 passed", actually against an untracked file on the author's machine. The fix also needs a `!cmake/*.cmake` exception, otherwise adding the file still leaves it untracked.
2. **libuv/flatcc gitlinks pointed at ghost commits** (recorded in `d1f647d`, never pushed upstream), so `git submodule update` failed with `not our ref`. Re-pinned to real tags: flatcc `v0.6.1`, libuv `v1.47.0` (1.47 rather than 1.53 because the examples rely on the old semantics of `uv_loop_init`).
3. **The `deps/mimalloc` gitlink was accidentally deleted in `d1f647d`** (while `.gitmodules` still declared it), and the default allocator is mimalloc → the default build was guaranteed to fail. Added back and pinned to `v2.2.7-37` (`8ff03b63`, reachable from `main`).
4. `build.sh`/`scripts/setup_deps.sh`/`tools/GENERATOR_QUICK.md`/`LICENSE` were referenced by docs but did not exist; `pyproject.toml`'s `uvrpc-gen` entry pointed at a nonexistent module.

## Dependency pins and build contract (durable)

- **flatcc must be built `-fPIC` and installed to `deps/flatcc/{bin,lib,include}`** — `uvrpc_shared` links it; non-PIC gives `R_X86_64_PC32 ... recompile with -fPIC` at `uvrpc.so` link time. `find_program(FLATCC_COMPILER)` prefers `deps/flatcc/bin`.
- **mimalloc is only searched when `UVRPC_ALLOCATOR_DEFAULT=mimalloc`**, vendored-only (a long-standing contract).
- **Submodules must be updated with `--force`**: an interrupted operation can leave a tree containing only `.git`, and `git submodule update` skips those (HEAD matches yet there are no files) — this is how `deps/gtest` and `deps/uthash` were left, needing `--force` or `git checkout -f`.
- **A local `git clone` copies HEAD, not the staging area**; to verify uncommitted changes, apply `git diff HEAD --binary` onto a clean `git worktree`, do not clone directly.
- **The cache variable names that override the search paths are `LIBUV_INSTALL_DIR` / `FLATCC_INSTALL_DIR` / `MIMALLOC_INSTALL_DIR`** (not `*_ROOT`). If the docs use the wrong name, readers think dependencies are set up while configure still fails at flatcc.

## The same kind of breakage in the docs site (fixed 2026-09-29)

`docs/node_modules/` had 1703 committed files, while `.gitignore:3`'s bare `dist/` rule excluded every npm package's executable payload from the commit — **the committed node_modules was metadata only**. 56 packages were measured to lack `dist`, including `vitepress` (missing `dist/node/cli.js`), `vite`, `vue`, all `@vue/*`, all `@shikijs/*`. As a result `npm run docs:build` failed on a clean clone with `ERR_MODULE_NOT_FOUND`, while `npm install` reported "up to date" because the lockfile integrity check passed and never restored the files — easily misdiagnosed as a broken environment. Diagnostic: for each `node_modules/*/package.json`, check whether the targets starting with `./dist` in `main`/`module`/`exports` exist.

Handled by "remove from version control": `git rm -r --cached docs/node_modules` (local files kept); `.gitignore` already had `docs/node_modules/` (ineffective for tracked files, effective now). `deploy-docs.yml` always used `npm ci`, so nothing changed on the CI side — meaning the GitHub Pages site was never built from this node_modules.

Deleted in the same batch: `docs/doxygen/` (579 generated HTML files committed into the repo, describing a dead layer already removed before slice 1). `docs/Doxyfile` is kept and generated locally on demand; `docs/doxygen/` was added to `.gitignore`.

**Lesson (applies to the whole repo)**: `.gitignore`'s `dist/` matches both the C++ artifact directory and npm package payload directories. Anything "committed under a path containing dist/" should be suspected of having been silently truncated; verifying a distribution must be re-run from a clean clone, never from existing workspace artifacts.

## Toolchain ceilings move underneath vendored dependencies (2026-10-28)

GitHub runner images were upgraded to CMake ≥ 4.0, which dropped compatibility with `cmake_minimum_required(VERSION < 3.5)`. flatcc v0.6.1 declares 2.8 (`deps/flatcc/CMakeLists.txt:5`), so the flatcc configure step in `scripts/setup_deps.sh` failed hard, and since **every CI job calls that script**, the whole pipeline went red together — the scheduled benchmark run of 10-25 was merely the first to hit it. Local cmake 3.31.10 only **warns** at the same floor, so "green at home, red on the runner" is the signature of this class.

Rules:

- **A dependency's build-tool floor is environment, not pin.** When it breaks, raise the policy floor, don't touch the gitlink: add `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` to flatcc's configure. Changing the flatcc commit is a gitlink change, i.e. reopening the door from item 2 above (gitlink pointing at a never-pushed ghost commit).
- **Determine the scope by reading each one, not guessing.** Of the five vendored dependencies only flatcc is out of range: libuv 3.9, mimalloc 3.18, gtest 3.16, and the project itself 3.15. The criterion is reading `cmake_minimum_required` in each `deps/*/CMakeLists.txt`.
- **Verify fixes on the real version.** If CMake 4 isn't installed locally, install a temporary copy (`pip install "cmake==4.*"` into a venv), reproduce the original error first, then verify the fix; reproducing only via CI trades a fix for another red round.
- **CI covers origin, not HEAD.** Also exposed here: main was 33 commits ahead of origin/main (the whole 10-12 ~ 10-18 lifecycle batch), and the last CI run was from 10-06. Those fixes backlogged locally had only local evidence; until pushed, do not treat them as "verified".

Two small facts checked along the way and **not fixed** (both in the same config section, easy to misread):

- `setup_deps.sh` passes `-DBUILD_FLATCC_TESTS=OFF`, an option that does not exist in flatcc v0.6.1 (the real name is `FLATCC_TEST`, default ON), so flatcc's own tests were being compiled all along.
- `FLATCC_INSTALL` defaults to OFF, so `cmake --install ... --prefix deps/flatcc` actually copies only headers. The real `deps/flatcc/bin/flatcc` and `deps/flatcc/lib/libflatcc{,rt}.a` are written **directly into the source tree at compile time**, because flatcc sets `dist_dir` to `PROJECT_SOURCE_DIR` (`deps/flatcc/CMakeLists.txt:162`). So empty `--install` output does not mean the build is broken.

## Three layers on the same chain (measured 2026-10-28, one layer per round)

The runner update did not break one thing but three, and **each layer only appears once the previous one is fixed** — each of the three CI rounds exposed only the next:

| Layer | Symptom | Breaker | Fix |
|---|---|---|---|
| 1 | flatcc configure fails hard | CMake ≥ 4.0 dropped < 3.5 compatibility (flatcc v0.6.1 declares 2.8) | `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` |
| 2 | `libflatccrt` fails to compile | GCC ≥ 12's `-Wunterminated-string-initialization` hitting flatcc's `-Werror` (only added for compiler versions it "believes clean"; its list stops at 11) | `-DFLATCC_ALLOW_WERROR=OFF` — flatcc's own switch. `-Wno-error=...` does **not** work: flatcc appends `-Werror` after the passed `CMAKE_C_FLAGS`, so the later flag wins |
| 3 | `uvrpc_client.c` / `tests/acceptance/connect_refund.c` fail to compile | GCC ≥ 15 upgrading `-Wimplicit-function-declaration` from warning to error | add the missing includes (below) |

Layer 3 is **not a toolchain problem, it is our own defect**: `b1e0ca9` added the `uvbus_set_conn_close_handler()` call to the client without `#include "uvbus_internal.h"` (`uvrpc_server.c` had it for the same call all along), and `connect_refund.c` uses `_exit()` without `<unistd.h>` (its sibling `client_sees_close.c` has it). The compiler upgrade only turned a long-existing shape into a hard error — an implicit declaration assumes `int` return and unknown parameters, which happened to work here.

**Rule: sweep the whole repo at once, don't fix and push one at a time.** `gcc -fsyntax-only -Werror=implicit-function-declaration -I<project include paths>` over every `.c` in `src/ tests/ examples/ fuzz/` answers the whole class in seconds.

## Warning gate: the grep wording was replaced by configure-time -Werror (2026-10-29)

The old gate was `make -C build 2>&1 | tee build.log` followed by `grep -iE "warning:|error:"`. Three holes, the first of which actually happened this round:

1. **It greps the compiler's wording, not the code's fact.** The same code is `warning:` under GCC 11 and `error:` under GCC 15; the gate checked which category this machine's compiler put it in, so it drifted with the toolchain. The preceding `Build` step had already printed the warning, but the gate did not look at that log.
2. **Incremental make output is empty.** Right after `Build`, a second make finds everything up to date, so `build.log` has no diagnostics → grep matches nothing → green. This makes it structurally impossible for it to alert, not "occasionally misses".
3. `grep ... | grep -qvE` made the pipeline discard `make`'s exit code (the workflow had no `pipefail`), so a failed build was not caught by this step either.

Now `option(UVRPC_WERROR)` (default ON) adds `-Werror` to `uvrpc` and `uvrpc_shared`, the two "Check warnings" steps in CI are deleted, and the gate is the compilation itself. The scope is only the library targets — `-Wall -Wextra -Wpedantic` were already only on those two; tests/examples are not gated. One downgrade: `-Wno-error=misleading-indentation`, because flatcc's own macro spelling in `generated/flatbuffers_common_builder.h` triggers 192 instances and that file is rewritten by flatcc on every build and cannot be fixed in place. Link-time glibc NSS notes (`getpwuid_r`…) are not compile diagnostics and -Werror does not affect them — the old gate had a whitelist just for them, which is evidence that it was matching wording.

Negative control (a project iron rule: a test that checks a constraint must first show it fails when the constraint is broken): inject an unused variable into `src/uvrpc_strerror.c`; the same tree built with `-DUVRPC_WERROR=ON` exits 2 reporting `[-Werror=unused-variable]`, while with OFF it exits 0 reporting `[-Wunused-variable]` at the same spot. The probe was reverted after the A/B.

**Measurement discipline hit again this round**: I swept all of `src/` with a hand-assembled `cc -fsyntax-only -Wall -Wextra -Wpedantic …`, got "0 warnings", and concluded -Werror could be turned on blindly; the real build had 192 on the same files. **Reconstructing the compile command line to measure means measuring with another configuration that may differ from the build contract** — a missing `-I` order, a `-D`, or the optimization level. Measure with the build itself (read the log after `make`, or take FLAGS verbatim from `build/CMakeFiles/<tgt>.dir/flags.make`), don't hand-write it. This is the same mistake as the grep gate in two versions: what was checked was not the object being constrained.


## Timeline

- time: 2026-09-28T16:50:36
  kind: decision
  summary: "Created this page: 构建分发断点的根因与依赖 pin 契约"
  source: "2026-09-28 切片1调查（git 考古 + 实测 configure）"
  affects: [build-distribution-breakage]

- time: 2026-09-28T18:40:04
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [build-distribution-breakage]

- time: 2026-09-28T18:40:21
  kind: reversal
  summary: "切片1自报的'零警告'在真新克隆上不成立：generated/ 被 gitignore，本机留的是旧 flatcc 的陈旧生成码，掩盖了两处警告。教训——验证分发必须从干净克隆重跑 flatcc，不能用工作区既有产物。"
  source: "2026-09-28 评审：fresh-clone 构建日志跑 CI gate 命令 => exit 1"
  affects: [build-distribution-breakage]

- time: 2026-09-28T18:40:21
  kind: decision
  summary: "uvrpc_merged 用 ar x 把所有归档解到同一目录再 ar rcs *.o，按 basename 压平——libuv 的 src/random.c 与 mimalloc 的 src/random.c 同名相撞，合并归档静默丢一个（链 -l:libuvrpc_full.a 报 undefined reference to uv_random）。改用 ar 的 MRI 脚本(CREATE/ADDLIB/SAVE)：不落地解包、无同名冲突；并在 uvrpc POST_BUILD 先快照 pristine 归档，否则每次重跑会把上一版 merged 再 ADDLIB 进去、无限增长。"
  source: "2026-09-28 评审：merged 成员 94≠95、nm 显示 uv_random 缺失；修复后 95/95 且幂等"
  affects: [build-distribution-breakage]

- time: 2026-09-29T02:25:23
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "2026-09-29 文档审计：npm 报 up-to-date 但 vitepress CLI 缺 dist/node/cli.js；扫描 node_modules 得 56 个包 payload 缺失"
  affects: [build-distribution-breakage]

- time: 2026-09-29T04:53:35
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "2026-09-29 决策落地：docs/node_modules 取消跟踪、docs/doxygen 删除"
  affects: [build-distribution-breakage]

- time: 2026-09-29T08:21:11
  kind: evidence
  summary: "CI 一直是红的：gh run list --workflow ci.yml 最近 20 次全部 failure，最早到 2026-02-19。今天定位两处真因：① DSL 生成目录指向源码树 generated/，产物在配置期尚不存在，add_executable 报 'Cannot find source file'，5 个 job 全挂；GENERATED 属性是目录作用域，须在使用它的子目录再设一次。② 示例目标强制 LINK_FLAGS=-static，与 -fsanitize=address 互斥（cc: cannot specify -static with -fsanitize=address），ASan/UBSan 构建无法产出；现按 CMAKE_C_FLAGS 含 -fsanitize 自动跳过静态链接"
  source: "按 ci.yml 原命令本地复现与验证：ASan 配置/构建通过，test_transport_lifetime 与 uvrpc_tests(43) 全绿 (2026-09-29)"
  affects: [build-distribution-breakage]

- time: 2026-09-29T08:33:16
  kind: evidence
  summary: "CI 修复后 8 个 job 绿了 7 个，最后一个 cppcheck 报 5 条：2 条是真的（uvrpc_server.c 把可能为 NULL 的 method 传给 HASH_FIND_STR 的键 —— 解码器允许无方法名，代码自己也写了 method ? method : \"(null)\"；以及 %s 直接传 NULL），3 条是误报（nread 声明为 ssize_t，cppcheck 建模成 intptr_t，LP64 下同型），加内联抑制注明理由。cppcheck 的抑制注释必须落在它归因的那一行（格式串所在行），放在参数行无效"
  source: "本地用 ci.yml 的 cppcheck 命令复现并清零 (2026-09-29)"
  affects: [build-distribution-breakage]

- time: 2026-09-29T08:40:55
  kind: reversal
  summary: "反转：CI 首次全绿。修完 DSL 生成目录/cppcheck 后，run 36543459605 的 8 个 job 与 CI、Benchmark、文档部署三条流水线全部 success —— 而此前可查的每一次运行（最近 20 次，最早 2026-02-19）都是 failure。构建/分发这条线从今天起由流水线本身守护"
  source: "gh run view 36543459605：非 success 的 job 数为 0 (2026-09-29)"
  affects: [build-distribution-breakage]

- time: 2026-10-01T07:54:23
  kind: evidence
  summary: "**示例腐化的根因是「从未注册」而非漏生成**（2026-09-30）：`examples/` 有 58 个源文件，实际产出二进制的 44 个，**23 个有源码无二进制**。逐个试编译后：**13 个编译干净、只是从未注册**（scenario_1~5、simple_stream_dsl、stream_api_demo、test_10_requests、test_semaphore/2、test_simple_server、uvbus_minimal/standalone/working_test）；`scenario_4_broadcast_mode` 是 `printf` 参数列表里误插一行 `fflush(stdout);` 的语法错误；`multi_service_loop_reuse` / `test_multi_services` 是 API 漂移（生成器 create_server 加了 registry 参数、create_client 加了 connect callback）；`rpc_dsl_usage_example` 的 include 路径写成了 `../../include/`（它并不在子目录里）。README 此前称这些「多数需要额外 schema 生成」—— **不实**，13 个只要注册即可。剩下 8 个确有障碍：5 个需要把 `generate_dsl` 从硬编码 log_service 泛化到多 schema（或为 rpc_example.fbs 生成 flatcc 读码器）；`stream_dsl_demo` 用了生成器不产出的类型（`_t` vs `_ref_t`，示例与生成器契约不一致）；`generated_client_example` / `test_retry` 需要 `rpc_benchmark_builder.h` 而仓库**从无** `rpc_benchmark.fbs`。判据：注册本身就是防腐化手段 —— 今天验收套件挖出的缺陷根因都是「没有测试会编译这段代码」"
  source: "examples/*.c 逐个试编译 + dist/bin 反查（2026-09-30）"
  affects: [build-distribution-breakage]

- time: 2026-10-01T10:17:37
  kind: reversal
  summary: "**生成器不剥离注释 —— 真实缺陷，已修**（2026-09-30）。`tools/uvrpcc.py` 的 `parse()` 把四个正则（namespace / table / enum / rpc_service）全部跑在**含注释的原文**上；逐行处理时虽剥离注释（第 117 行），但 service 正则扫的是全文。于是 `schema/rpc_api.fbs` 里那段讲语法的块注释被当成真 service，生成 `rpc_servicename_*.c` 引用不存在的 `rpc_ResponseType_table_t`，**任何用到该 schema 的目标都链接失败**。修法：读入后一次性 `re.sub` 剥离块注释与行注释再解析，下游全部干净。同时 `generate_dsl` 从硬编码单个 schema 泛化为 `uvrpc_dsl_generate(prefix schema outdir ...)` 函数，并导出 `${prefix}_SOURCES` / `${prefix}_CLIENT_SOURCES` / `${prefix}_APIS` 三个命名列表 —— 变量名不能含路径里的斜杠，且 server stub 会引用本 service 的 handler，只用客户端的 demo 不该被迫实现它（`test_multi_services` 即是）。另一个真实发现：**server stub 链接即要求实现该 service 的 handler**，所以不能把两个 schema 的生成源合并进同一个变量（曾导致 `dsl_codegen_test` 与 log_service demo 被 rpc_api 源污染而链接失败）。`rpc_user_impl.c` **故意没有 `main`** —— 它是实现片段，不该注册为可执行目标。示例从 23 个无二进制降到 4 个（`generated_client_example` / `test_retry` 需要仓库从未存在的 `rpc_benchmark.fbs`；`stream_dsl_demo` 用生成器不产出的 `_t` 而非 `_ref_t`）"
  source: "gcc -c 定位到 rpc_servicename_client.c:146 undefined type（2026-09-30）"
  affects: [build-distribution-breakage]

- time: 2026-10-01T10:53:56
  kind: evidence
  summary: "**58 个示例源码，57 个产出二进制**（2026-09-30 完成）。唯一例外 `rpc_user_impl.c` **故意没有 `main`** —— 它是「填入你的服务逻辑」的实现片段，不是可运行程序，正确用法是连同生成的 `_server_stub.c` 编进自己的可执行文件（README 已给出 cc 命令）。最后三个的根因各不相同：**(1) `stream_dsl_demo.c` 把 flatbuffers 读法写成 C++ 成员访问**（`chunk->chunk_id`）并用一个两边都不存在的类型 `StreamRequest_t`；flatcc 的 `as_root` 返回表指针，字段必须走生成的访问器 `StreamChunk_chunk_id(chunk)`；另有一个 wrapper 函数定义嵌在 `main` 内部（C89 不允许嵌套函数）。**(2) `test_retry.c` / `generated_client_example.c` 对着一个早已改名的 API 世代写的**：`rpc_client_create()`（现为 config + `uvrpc_client_create`）、响应字段 `resp->data`（现为 `resp->result`）、`BenchmarkService_Add()`（不存在）、`rpc_benchmark.fbs`（仓库从未有）。**重试功能本身一直存在**，只是搬到了 client 上（`uvrpc_client_set_max_retries(client, n)`），所以这是可救的漂移而非虚构特性 —— 注意与更早的 `rpc_register_all()` / `MathService_Add()` 区分，后者确实从未实现。修法：把 `schema/benchmark.fbs` 也接入 `uvrpc_dsl_generate`，用其 `rpc_service BenchmarkService` 生成 `uvrpc_benchmarkservice_Add`。**(3) 连接回调是 `uvrpc_client_connect_with_callback()`**，`uvrpc_client_connect()` 无回调参数 —— 写示例时容易踩「看起来应该带回调」的直觉"
  source: "58/57 产出核对；flatcc 访问器与 as_root 语义查 deps/flatcc flatbuffers_common_reader.h:575（2026-09-30）"
  affects: [build-distribution-breakage]

- time: 2026-10-01T11:39:35
  kind: reversal
  summary: "**构建竞态：uvrpc_merged 覆盖 libuvrpc.a 与链接并发**（已修，2026-09-30）。`uvrpc_merged` 是 `ALL` 目标，它刻意把 `dist/lib/libuvrpc_full.a` **覆盖**到 `dist/lib/libuvrpc.a`（因为示例用 `-static` 链合并归档，需要 libuv/flatcc 内联）。但所有示例目标链的是 CMake 目标 `uvrpc`，CMake **完全不知道**这个文件路径会被重写 —— 于是 `ld` 可能正在读 `libuvrpc.a` 时被覆盖，报 `error adding symbols: no more archived files`。**今天新增约 20 个示例目标后并发链接者暴增，CI 的 ASan job 首次暴露**；本地表现为需要反复 `rm -rf dist`，我当时误判为「共享 dist 的混合状态」，实际是同一个缺陷。修法：给每个链 `uvrpc` 的目标加 `add_dependencies(<t> uvrpc_merged)`（示例 14 处显式 + tests/ 与 tests/integration/ 各用 `get_property(BUILDSYSTEM_TARGETS)` 批量加）。验证：CI 同样的 ASan 配置连做三次干净构建，0 错误。注意 `BUILDSYSTEM_TARGETS` 不含子目录目标，所以 integration 子目录要单独加"
  source: "CI 日志 'error adding symbols: no more archived files' + CMakeLists.txt:374 的 copy 指令（2026-09-30）"
  affects: [build-distribution-breakage]

- time: 2026-10-01T12:11:25
  kind: reversal
  summary: "**CI 的 warning-clean 检查抓出两类问题**（已修，2026-09-30）。**(1) 嵌套函数导致可执行栈**：`examples/udp_rpc_demo.c` 有 2 个、`tests/unit/test_boundary_values.c` 有 19 个回调定义在函数体内（GNU 扩展，trampoline 落在栈上），使目标文件带可执行 .note.GNU-stack，链接器告警 `requires executable stack` 而 CI 判定失败。修法：全部移到文件作用域；原本靠嵌套捕获的 `ctx` / `max_size` / `chunks_received` 改走回调本来就有的 `void* ctx` 参数（两个标量加进 `test_context_t`）。**踩坑**：给结构体加字段后，原有的位置化初始化会把 `&loop` 悄悄挪进新字段 —— 已全部改为零初始化加逐字段赋值。**(2) 生成的客户端 API 签名是 POJO 不是 flatcc 指针**：生成的 wrapper 签名形如 `const benchmark_AddRequest_t*`，而 `benchmark_AddRequest_t` 是生成器在 `*_rpc_common.h` 里造的 **POJO 结构体**，不是 flatcc 的表指针类型。我先前三个示例直接传了 `*_as_root()` 的表指针，触发 `-Wincompatible-pointer-types`（CI 失败）。正确用法是填 POJO 再传地址，**不需要手搓 flatbuffers**。注意该 API **非对称**：请求侧是 POJO（代你序列化），响应侧回调拿的仍是原始字节（需 `*_as_root` 解析）。**另发现一个从未运行的死测试**：`tests/unit/test_boundary_values.c` 有 main、有 9 月 23 日签入的二进制，但**没有构建目标** —— 几个月来从未编译、从未在 CI 跑。注册后发现它本身是坏的：9 个轮询循环用 `uv_run(UV_RUN_DEFAULT)`，而监听的 server 让 loop 永不返回，第一个调用就死锁（旧二进制同样卡，只是卡在更后面）。最小探针证明**库没问题**（connect/请求/响应全通）。修好轮询后 Test 1 仍断言失败（空响应未到达），**判定超出「修 CI 警告」的范围 —— 修到能跑等于重写一个 900 行套件，故撤销注册**，但保留可执行栈修复（CI 需要）与其内部改进"
  source: "CI 日志 'requires executable stack' + 三个示例的 -Wincompatible-pointer-types；最小探针 /tmp/p1 证明库正常（2026-09-30）"
  affects: [build-distribution-breakage]

- time: 2026-10-06T00:03:27
  kind: evidence
  summary: "**frame decoder fuzzer 已接入 CI 并跑 4500 万次**（2026-10-06）。攻击面是网络库的解码路径，fuzz job 用 clang + libFuzzer 直接编译（不走 CMake，因 libFuzzer 自带 main 会让 CMake 编译器测试失败），本地 160 万次/9 秒无崩溃，CI 上 4500 万次/61 秒无崩溃无 UB。**两个坑**：(1) `rpc_reader.h` 是 flatcc 构建产物**不入库**，fuzz job 绕过 CMake 时必须在编译前手动跑 `flatcc -c -v -w -o generated schema/rpc.fbs`（镜像 generate_flatcc）。(2) **YAML 重复键**：把生成步骤插进前一个 step 的 name 和 run 之间会产生重复 `run:` 键；Python 的 `yaml.safe_load` **默认保留最后一个重复键、不报错**，本地看起来有效但 GitHub 直接拒绝整个 workflow（run 在启动前即失败，报 workflow file issue）。修后必须用会抛异常的自定义 loader 检测重复键，不能信默认解析。判据：CI 的构建错误要区分『workflow 语法层』与『任务执行层』——前者任何 job 都不会跑"
  source: ".github/workflows/ci.yml fuzz job；CI 日志 Done 45029162 runs（2026-10-05）"
  affects: [build-distribution-breakage]

- time: 2026-10-28T13:47:56
  kind: decision
  summary: "补一节「工具链天花板会在 vendored 依赖下面移动」：runner 升到 CMake 4 后 flatcc 的 2.8 下限硬失败并带走所有 job，本地 3.31 只警告；规则是抬策略下限不动 gitlink、逐个读 cmake_minimum_required 定范围、修复要在真版本上先复现；并记下 CI 覆盖 origin 而非 HEAD（当时积压 33 个未推 commit）。"
  source: "2026-10-28 commit b5d77aa + gh run 40176598575 日志 + 本地 CMake 4.4.4 复现"
  affects: [build-distribution-breakage]

- time: 2026-10-28T14:05:12
  kind: decision
  summary: "补两节：runner 更新是三层链（CMake floor → flatcc -Werror × GCC 15 警告升级 → 我们自己两处缺 include），每层只在上一层修好后现形，规则是一次 -fsyntax-only -Werror=implicit-function-declaration 扫全仓；并记下警告闸门的三个洞 —— 它 grep 编译器的措辞而不是代码的事实，增量 make 输出为空，管道丢掉 make 退出码（本轮未修）。"
  source: "2026-10-28 commits 2c3e439 / 1976080 + gh run 40640382388、40641013547 日志"
  affects: [build-distribution-breakage]

- time: 2026-10-28T14:10:43
  kind: note
  summary: "三层链闭合：run 40641803471 全部 13 个 job 通过（含 ubuntu-latest 的 GCC 15、ASan、UBSan、cppcheck、fuzz），100% ctest 190/190 ×2 job。顺带查出一个覆盖洞：ci.yml 里没有任何 custom 分配器的 job，而 allocator_ownership 这道门禁注册在 if(UVRPC_ALLOCATOR_DEFAULT STREQUAL \"custom\") 里（tests/CMakeLists.txt:1007），即切片 8 那道「跨堆释放」门禁今天从来没在 CI 上跑过 —— 本页时间线里「CI 新增 custom-allocator job」那句已不成立。本地/CI 测试数 195 与 190 的差额正是这类按配置注册的用例。"
  source: "2026-10-28 gh run 40641803471（13 job 全绿）+ tests/CMakeLists.txt:1007 与 ci.yml 对照"
  affects: [build-distribution-breakage]

- time: 2026-10-29T20:25:22
  kind: reversal
  summary: "更正上一条的「覆盖洞」定性：CI 从来没有丢过 custom-allocator job，它是 2026-10-01 被有意撤掉的。时间线是 b139f82（2026-09-29）加上测试与 job → 687418f（2026-10-01）以零可变全局为由删除可插拔分配器 → cb7a60b 撤掉 job 并在提交信息与 docs/architecture/integration.md 里如实写明这是覆盖下降。撤得干净的是 CI；留下的是 tests/allocator_ownership_test.c 和它 if(UVRPC_ALLOCATOR_DEFAULT STREQUAL \"custom\") 的注册块，而 CMakeLists.txt:49 对 custom 直接 FATAL_ERROR，所以那道门禁不可能失败也不可能在任何构建里注册 —— 2026-10-28 一并删除。结论改写为：跨堆释放的覆盖不是「本轮才发现丢了」，而是 10-01 就声明丢了、无法在当前任何构建里恢复（mimalloc 下 mi_free(malloc(64)) 实测静默返回），契约只由 uvrpc_free_encoded() 结构性守住。上一条里「本地/CI 测试数 195 与 190 的差额正是这类按配置注册的用例」同时作废：该用例在任何构建里都不注册，那 5 个差额原因未查。可迁移的教训仍是 cb7a60b 提交里那句：删能力时要找「谁依赖它」，不是「谁调用它的符号」——构建配置、CI job、文档示例、以及别人写的回归测试，符号搜索一个也看不见；本轮补一条：更正一条结论时，先查 git 里那道门禁是被忽略还是被撤销，「不在了」有三种不同的原因，修法各不相同。"
  source: "git log -S'custom-allocator' -- .github/workflows/ci.yml（b139f82 加、cb7a60b 删）+ 687418f + tests/CMakeLists.txt 与 CMakeLists.txt:49 对照"
  affects: [build-distribution-breakage]

- time: 2026-10-29T20:35:08
  kind: decision
  summary: "把「警告闸门（本轮未修）」改写为已修：UVRPC_WERROR/-Werror 的形状与范围、flatcc 头文件那一处降级、负控制 A/B 结果，并记下用重建命令行测量导致的假绿灯"
  source: brain update-truth
  affects: [build-distribution-breakage]

- time: 2026-10-29T20:45:50
  kind: evidence
  summary: "新闸门第一轮就抓到缺陷并自证有效：run 40874671816 只有 debug-logging-build 红，报 include/uvrpc.h:32 展开处「format ‘%p’ expects argument of type ‘void *’, but argument 4 has type ‘uvrpc_server_t *’」，落点 src/uvrpc_server.c:97。旧闸门三轮都放过了它，原因各不相同且互相独立：它 grep 的日志本来为空、它匹配措辞、而这句 fprintf 只在 UVRPC_DEBUG_LOGGING=ON 时才参与编译（宏关闭时展开为 ((void)0)，格式检查随之消失）—— 也就是说这个缺陷只在 CI 里唯一那个开日志的 job 里可见。同配置本地复现 → 补 (void*)  cast（树里其余 %p 站点早就这么写）→ run 40875460558 全部 13 job 绿，含 ubuntu-latest 的 GCC 15 与 system/mimalloc 两条分配器路径。结论：generated/ 那一类降级在 GCC 15 下够用，没有新的类需要放行。"
  source: "gh run 40875460558（13 job 全绿）与其前一轮 40874671816 的 debug-logging-build 失败日志 + 本地 -DUVRPC_DEBUG_LOGGING=ON 复现"
  affects: [build-distribution-breakage]

- time: 2026-11-09T16:56:11
  kind: evidence
  summary: "**发布重切与 DSL 门禁的隐性依赖（2026-11-09）**。v0.1.0 从 2026-10-06 的 db6d59a 前移到 9b5fe96（+45 commits）：干净 mimalloc release 构建重新打包，199/199 ctest 通过，资产下载 sha256 与本地一致（1dda7267…）；资产布局不变。同时核实 Open items 第 13 项（uvrpcc 生成产物）已随 69251a3/dbeb9ab 收口：dist/bin/log_service_demo 实测跑通、退出 0。但发现 CI 里的 DSL 门禁建立在一个未声明的依赖上——codegen 目标只在解释器能 import jinja2 时存在，缺失时 CMake 只打印一行 status 就静默跳过 log_service 两个 demo 与 dsl_codegen 测试；runner 镜像恰好自带（22.04 的 /usr/bin/python3.10、latest 的 python3.14，configure 日志可查），所以门禁只是碰巧成立。现 CI 的 build-and-test 显式安装 jinja2，镜像变更不会再把它退化成跳过行。另：main 上两个非发布提交的提交信息曾被 force-push 修正——首个版本把根因写成\"runner 没有 jinja2\"，与日志事实相反，已改为\"未声明依赖\"。"
  source: "2026-11-09 tag v0.1.0 重切 + ci.yml configure 日志（python3.10/python3.14 均可 import jinja2）"
  affects: [build-distribution-breakage]

- time: 2026-11-09T21:09:59
  kind: evidence
  summary: "**DSL 生成的三处静默缺陷，是\"用真实服务跑一遍\"发现的（2026-11-09）**。1) *_sync() 建了 async ctx 却从不进入 running block，uvrpc_async_timeout() 因此一律返回 INVALID_STATE——生成的所有同步调用从未成功过一次；2) server stub 用 uvrpc_request_send_response() 上报 handler 的非 OK 返回，而该函数忽略 status 且帧类型是 success，拒绝被客户端收成 UVRPC_OK + 空 payload；改用 uvrpc_response_send_error()；3) sync 字符串字段指向已释放缓冲（见 [[callback-must-not-lend-borrowed-storage]]）。三者都没被测到，因为 dsl_codegen_test 只覆盖编解码、没有连接与同步调用。修法：模板修三处 + 新增 tests/generated_api_test.c（SAMELOOP 单进程，覆盖 sync、字符串所有权、拒绝帧），ctest 200/200。**遗留**：rpc_common.c.j2 的 Promise.all/any/race 仍是别名赋值，需补复制与释放。"
  source: "schema/kv.fbs + examples/kv_{server,client}.c 实测；ctest 200/200（2026-11-09）"
  affects: [build-distribution-breakage]

- time: 2026-11-09T23:57:43
  kind: reversal
  summary: "**组合调用的字符串所有权已修，之前的\"遗留\"项关闭（2026-11-09）**。更正上一轮的表述： 只生成  与 ，**没有 race**。两者都把响应里的 string 按指针别名返回，而  在函数返回前就释放了来源缓冲——第一个调用者就会拿到悬垂指针。修法：顶层 string 与 struct array 元素内 string 一律 ，并生成 （仅内容， 的结构体归调用方）与 （内容 +  分配的数组）；字符串用  释放、calloc 数组用  释放。另： 向量模板不支持（会按指针 memcpy），现在在  解析阶段直接报错退出，而不是生成静默损坏的代码。"
  source: "tools/templates/rpc_common.{c,h}.j2 + tests/generated_api_test.c（get_all/get_any，valgrind 0 errors，ctest 200/200）"
  affects: [build-distribution-breakage]

- time: 2026-11-10T00:00:15
  kind: reversal
  summary: "**更正上一条 reversal 的文字损坏（2026-11-09）**：上一条摘要里的反引号标识符被 shell 展开吞掉，完整语义如下。`rpc_common.c.j2` 只生成 `_all` 与 `_any`（**没有 race**，更正此前表述）。两者原先都把响应里的 string 按指针别名返回，而 `uvrpc_async_result_free()` 在函数返回前释放了来源缓冲，第一个调用者即拿到悬垂指针。修法：顶层 string 与 struct array 元素内 string 一律 `uvrpc_strdup()`；生成 `uvrpc_<svc>_<M>_result_free(struct*)`（只释放内容，`_any` 的结构体归调用方）与 `..._results_free(struct*, int)`（内容 + `_all` 分配的数组）；字符串用 `uvrpc_free()`、calloc 数组用 `free()`。另：`[string]` 向量模板不支持（会按指针 memcpy），现在由 `uvrpcc.py` 解析阶段报错退出。"
  source: "tools/templates/rpc_common.{c,h}.j2 + tools/uvrpcc.py（2026-11-09）"
  affects: [build-distribution-breakage]

- time: 2026-12-16T12:44:50
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [build-distribution-breakage]
