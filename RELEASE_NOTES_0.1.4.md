# uvrpc 0.1.4

2026-12-21. The first release since v0.1.3 (2026-11-26): 298 commits of
hardening, plus the packaging and documentation work. `CHANGELOG.md` has the
full grouped list; every line there names a commit.

## Highlights

- **uvasync teardown**: a task settling after `uvasync_scheduler_destroy()` no
  longer reads a freed scheduler (`17296d6`), and queued permit promises and
  abandoned permits are released (`279e012`, `d8a41dc`).
- **Transports**: IPC read-buffer overflow closes and reports like TCP
  (`56d4a84`); a frame that cannot be copied no longer discards the frames
  behind it (`a52856d`).
- **Codegen**: `uvrpcc` refuses schema shapes it cannot generate (direct table
  fields, struct/union fields, C/C++ keywords, `_size` collisions, includes,
  broadcast services) instead of emitting uncompilable C (`c07d3f7`,
  `73e11b6`, `516ec27`, `a3cfb6d`, `85c6d5a`); dotted namespaces, field
  defaults and one-line method lists are handled (`ed605b7`, `54bae9a`,
  `03c8cdb`).
- **Packaging**: `cmake --install` works, with a CMake package config and a
  relocatable pkg-config file (`8599ecc`).
- **Docs**: API reference with six module pages and a header-checked index
  (`5fe7eed`, `54824f7`, `d104f15`); payload edges corrected to
  65480/65480/65440 (`d94396f`, `cf1eba2`).

## Install

```bash
./scripts/setup_deps.sh
./build.sh
cmake --install build --prefix /your/prefix
```

Then either:

```cmake
find_package(uvrpc CONFIG REQUIRED)
target_link_libraries(app PRIVATE uvrpc::uvrpc_full)   # or uvrpc::uvrpc
```

or:

```bash
cc app.c $(pkg-config --cflags --libs uvrpc) -o app   # shared library
```

## Verification

```bash
./scripts/release_check.sh
```

runs the full CTest suite, a valgrind sample and prints the hash. On this tree:
303/303 tests, valgrind sample 3/3 clean. The script prints the hash of
whatever commit is checked out -- run it on the tag to reproduce the release
number.

## Docs

- API reference: https://adam-ikari.github.io/uvrpc/api-reference/
- Single-thread model and payload limits: https://adam-ikari.github.io/uvrpc/guide/single-thread-model
- Build and install: https://adam-ikari.github.io/uvrpc/build-install
