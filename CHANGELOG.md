# Changelog

All notable changes to uvrpc, newest first. The format follows
[Keep a Changelog](https://keepachangelog.com/) and the versions follow
SemVer. The version in `CMakeLists.txt` is the one being prepared: it matches
the latest tag except between a release and the next one.

## [0.1.5] - Unreleased

29 commits since v0.1.4, mostly the test and documentation debt the release
review turned up.

### Fixed

- The build now works with clang as well as gcc: 77 sources were missing their
  final newline, the log macros used a GNU variadic extension, and the C++
  standard was never declared (gtest needs C++17; gcc defaults to gnu++17,
  clang 14 to gnu++14) (`338a9ec`).
- `uvrpc_config_set_address()` allocates the new address before freeing the
  old one: a failed allocation used to leave a config that could no longer
  create a server (`9936bba`).

### Tests

- `api_index_check`: the API index must match the public headers one to one,
  carry valid status marks, and every public function must be used somewhere
  in tests/examples/benchmark (`4940efc`, `d104f15`, `15a92c6`).
- The 28 `uvrpcc` parser tests run in ctest (`cd63409`).
- Streamed responses over TCP/IPC, and the pending slot held across
  `ResponseMore` (`1059520`, `0259d16`).
- The address prefix selects the transport (`206e42b`); transport lifetime
  covers TCP/IPC and asserts the loop closes (`617981f`).
- The examples README may only name binaries that exist and are non-empty
  (`5e93560`, `90fa17a`).
- Mutation pins for `set_address` and the stream slot (`dd87af9`, `7594d5f`,
  `e52383c`).

### Build

- `release_check.sh` also builds the docs site (`3dbe25d`).

### Docs

- `RELEASING.md` (`5a98077`), the API reference pages and their index, and
  the test READMEs corrected to commands that exist (`bc28064`, `45cb158`,
  `a662c7b`, `3df0110`, `209aa5f`).
- The examples README and the header examples corrected (`670ccdc`,
  `fce3679`, `5d60874`, `8cd93d7`).

## [0.1.4] - 2026-12-21

298 commits since v0.1.3. Grouped by area; each line names a commit inside
`git log v0.1.3..HEAD`, which is the complete list.

### Fixed

- **uvasync teardown**: a task settling after `uvasync_scheduler_destroy()`
  read a freed scheduler (`17296d6`); queued permit promises and abandoned
  permits were never released (`279e012`, `d8a41dc`); batch result outputs
  were left half-set when an allocation failed (`1147a06`).
- **Transports**: IPC read-buffer overflow now closes and reports like TCP
  (`56d4a84`); a frame that cannot be copied is dropped without discarding the
  frames buffered behind it (`a52856d`); a read-buffer allocation failure is no
  longer treated as a peer disconnect (`200fcaa`); the server tracking table
  answers a request it cannot track (`32d4244`).
- **Primitives**: single-slot APIs refuse a second owner instead of silently
  dropping the first (`3b45e8d` waitgroup promise, `97ed7ac` then callback);
  msgid 0 is never handed out (`9cf2595`).
- **Codegen (`uvrpcc`)**: shapes that produced uncompilable C are refused with
  a message -- direct table fields, struct/union fields, C/C++ keyword names,
  array `_size` collisions, includes, broadcast services (`c07d3f7`,
  `73e11b6`, `516ec27`, `a3cfb6d`, `85c6d5a`); dotted namespaces are mangled
  like flatcc (`ed605b7`); field defaults no longer leak into the type
  (`54bae9a`); methods are split on `;`, so one line cannot lose the second
  (`03c8cdb`).
- **Build and examples**: quickstart no longer aborts when jinja2 cannot be
  installed (`2d0a0e2`); the cross-thread flag in `uvbus_standalone_test` is
  locked (`c3ac862`).

### Added

- `full_archive_smoke`: a CMake target that links `libuvrpc_full.a` (previously
  only a CI shell step did) (`97321d4`).
- `scripts/coverage.sh`, the local line-coverage recipe (`56e2ef6`).
- Streamed responses over TCP and IPC, not only INPROC (`1059520`).
- TSan builds runnable with `setarch -R` on hosts with high ASLR entropy
  (`e1d1588`).
- A minimal microservice composition example (`5bd4c83`).
- Install rules, a CMake package config and a relocatable pkg-config file:
  `find_package(uvrpc CONFIG)` gives `uvrpc::uvrpc_full` and `uvrpc::uvrpc`
  (`8599ecc`).
- `scripts/release_check.sh`: the suite, a valgrind sample and the hash in
  one command (`7b7c885`).
- API reference under `docs/api-reference/`: six module pages with compiled
  examples and an index checked against the public headers by ctest
  (`5fe7eed`, `54824f7`, `d104f15`).

### Tests

- Mutation gate: 55 entries, a per-mutation timeout, multi-line anchors, and
  two repaired dead anchors (`f67f5c7`, `27ced07`, `c03d8d2`, `9010d26`,
  `d0de722`, `7594d5f`, `e52383c`).
- Randomized stream section in `protocol_robustness`, fixed seeds, extendable
  with `UVRPC_ROBUSTNESS_SEEDS` (`8044bcc`, `e13ff76`).
- Valgrind variants for the overflow teardown and scheduler teardown
  (`326d6f5`, `scheduler_destroy_pending`).

### Docs

- Payload edges corrected to 65480 (TCP), 65480 (IPC), 65440 (UDP); the
  cross-transport bound is 65440 (`d94396f`, `cf1eba2`). The brain records the
  same correction.
- The two shapes of "frame too large" (bad prefix vs read-buffer overflow) are
  described separately (`5eaf94d`).

## [0.1.3] - 2026-11-26

Release engineering follow-up: the release asset link gate, comment fixes and
the `tcp_capacity` test fix. Asset `uvrpc-0.1.3-linux-x86_64.tar.gz`, SONAME
unchanged (`libuvrpc.so.0`).

## [0.1.2] - 2026-11-25

Specific error codes instead of a bare `UVRPC_ERROR`, a gate for real links in
the release assets, and comment fixes.

## [0.1.1] - 2026-11-25

First cut created on top of v0.1.0 (not overwriting it): LICENSE, the missing
symbol in `libuvrpc_full.a`, and the release asset layout
(`include/` + `libuvrpc.a` + `libuvrpc_full.a` + `libuvrpc.so.0.1.x`).

## [0.1.0] - 2026-10-29

First tagged release, after the production-hardening iteration (event-loop
misuse, UAF and transport fixes; zero mutable globals; ASan and cppcheck in CI).
