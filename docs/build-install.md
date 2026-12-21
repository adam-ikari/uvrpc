# UVRPC Build and Installation Guide

## System requirements

### Operating system
- Linux (recommended, fully covered by CI)
- macOS
- Windows: WSL only. The source has no `#ifdef _WIN32` branches, CMake uses GCC-style
  `-static -pthread` link flags, and there is no MSVC CI job, so do not plan on a native Windows build.

### Compiler
- GCC >= 4.9
- Clang >= 3.5

### Build tools
- CMake >= 3.15
- Make or Ninja

## Dependencies

### Required
- libuv >= 1.0
- FlatCC >= 0.6.0
- uthash

### Optional
- mimalloc >= 1.0 (high-performance allocator)
- gtest >= 1.10 (unit tests)

## Installing dependencies

### Ubuntu/Debian

```bash
# install build tools
sudo apt-get update
sudo apt-get install -y build-essential cmake git

# install libuv
sudo apt-get install -y libuv1-dev

# clone the project (with its other dependencies)
git clone --recursive https://github.com/adam-ikari/uvrpc.git
cd uvrpc

# set up the remaining dependencies
./scripts/setup_deps.sh
```

### macOS

```bash
# install Homebrew
/bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"

# install dependencies
brew install cmake libuv

# clone the project (with its other dependencies)
git clone --recursive https://github.com/adam-ikari/uvrpc.git
cd uvrpc

# set up the remaining dependencies
./scripts/setup_deps.sh
```

### Building dependencies from source

`scripts/setup_deps.sh` is the official path: it builds each dependency in the directory layout
`cmake/Dependencies.cmake` expects. libuv / gtest / mimalloc are built but not installed (artifacts
stay in `deps/<x>/build/`), while flatcc is additionally installed with `--prefix deps/flatcc`
(so that `bin/flatcc` exists). Doing the steps by hand must keep the same output locations, or
configure will not find them:

```bash
git submodule update --init --recursive --force

cmake -S deps/libuv -B deps/libuv/build \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
cmake --build deps/libuv/build -j

cmake -S deps/flatcc -B deps/flatcc/build \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_FLATCC_TESTS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
cmake --build deps/flatcc/build -j
cmake --install deps/flatcc/build --prefix deps/flatcc

cmake -S deps/mimalloc -B deps/mimalloc/build \
    -DCMAKE_BUILD_TYPE=Release -DMI_BUILD_SHARED=OFF -DMI_BUILD_STATIC=ON \
    -DMI_BUILD_TESTS=OFF -DMI_BUILD_OBJECT=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
cmake --build deps/mimalloc/build -j

cmake -S deps/gtest -B deps/gtest/build \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_GMOCK=OFF -DINSTALL_GTEST=OFF
cmake --build deps/gtest/build -j
```

`-DCMAKE_POSITION_INDEPENDENT_CODE=ON` is not optional: `uvrpc_shared` links these object files into a shared library.

Override lookup locations with these cache variables: `LIBUV_INSTALL_DIR`, `FLATCC_INSTALL_DIR`, `MIMALLOC_INSTALL_DIR`.

## Build options

### With the build script (recommended)

Dependencies must be built first: `cmake` cannot find a system flatcc, so the first step is always `setup_deps.sh`.

```bash
./scripts/setup_deps.sh           # pull submodules and build libuv/flatcc/mimalloc/gtest

# default build (Release, mimalloc)
./build.sh

# Debug build
./build.sh debug

# system allocator
./build.sh release system
```

### With CMake

```bash
./scripts/setup_deps.sh    # build dependencies first, or configure fails at flatcc

# create the build directory
mkdir build && cd build

# configure (Release by default, mimalloc)
cmake ..

# Debug
cmake -DCMAKE_BUILD_TYPE=Debug ..

# system allocator
cmake -DUVRPC_ALLOCATOR_DEFAULT=system ..

# custom install prefix
cmake -DCMAKE_INSTALL_PREFIX=/usr/local ..

# compile
make -j$(nproc)

# run tests (tests are not built by default; needs -DUVRPC_BUILD_TESTS=ON)
ctest --output-on-failure

# install
sudo make install
```

### CMake options

| Option | Default | Description |
|-----|-------|------|
| CMAKE_BUILD_TYPE | Release | Build type (Debug/Release/RelWithDebInfo) |
| UVRPC_ALLOCATOR_DEFAULT | mimalloc | Memory allocator (system/mimalloc) |
| UVRPC_BUILD_TESTS | OFF | Build tests |
| UVRPC_BUILD_EXAMPLES | ON | Build examples |
| UVRPC_DEBUG_LOGGING | OFF | Enable debug logging |
| UVRPC_WERROR | ON | Library targets treat warnings as errors (`-Wall -Wextra -Wpedantic -Werror`); pass `-DUVRPC_WERROR=OFF` when a new compiler version breaks the build |
| UVRPC_ENABLE_TLS | OFF | Enable TLS on the TCP transport (mandatory mTLS; run `UVRPC_WITH_TLS=1 ./scripts/setup_deps.sh` first); see [TLS](/guide/tls) |
| CMAKE_INSTALL_PREFIX | /usr/local | Install prefix |

## Build outputs

### Static library
- `dist/lib/libuvrpc.a` - the UVRPC static library

### Executables
- `dist/bin/simple_server` - simple server example
- `dist/bin/simple_client` - simple client example
- `dist/bin/uvrpc_tests` - unit tests (built only with `-DUVRPC_BUILD_TESTS=ON`)
- `dist/bin/test_tcp` - TCP integration test
- `dist/bin/perf_benchmark` - performance benchmark

### Headers
- `include/uvrpc.h` - main header
- `include/uvrpc_allocator.h` - allocator header

### Shared and merged libraries
- `dist/lib/libuvrpc.so.0.1.4` - the shared library (SONAME `libuvrpc.so.0`);
  it embeds libuv, flatcc and mimalloc, so it needs nothing else at link time
- `dist/lib/libuvrpc_full.a` - the merged static archive: uvrpc plus libuv,
  flatcc (and mimalloc when it is the allocator)

## Installing

```bash
cmake --install build --prefix /your/prefix
```

installs the headers (including libuv's, because the public headers include
`<uv.h>`), `libuvrpc.a`, the shared library and `libuvrpc_full.a`, plus a CMake
package config and a pkg-config file.

```cmake
find_package(uvrpc CONFIG REQUIRED)
target_link_libraries(app PRIVATE uvrpc::uvrpc_full)   # self-contained
# or: uvrpc::uvrpc                                   # the shared library
```

```bash
# shared library
cc app.c $(pkg-config --cflags --libs uvrpc) -o app
```

`libuvrpc.a` alone is not self-contained: link libuv, flatcc and (with the
default allocator) mimalloc yourself, or use `libuvrpc_full.a`.

## Running tests

### Unit tests

```bash
# run all unit tests
./dist/bin/uvrpc_tests

# filter by test case name
./dist/bin/uvrpc_tests --gtest_filter=AllocatorTest.*

# list all test case names (gtest has no --gtest_verbose)
./dist/bin/uvrpc_tests --gtest_list_tests

# UVRPC's own debug logging is a build option, not a runtime switch
# cmake -DUVRPC_DEBUG_LOGGING=ON ..
```

### Integration tests

```bash
# TCP integration test
./dist/bin/test_tcp

# UDP integration test (not implemented yet)
./dist/bin/test_udp

# IPC integration test (not implemented yet)
./dist/bin/test_ipc
```

### Performance tests

Use `perf_benchmark` to measure round-trip latency and throughput per transport (sequential ping-pong, single thread):

```bash
# build (Release, debug logging off for accurate timing)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DUVRPC_DEBUG_LOGGING=OFF
cmake --build build --target perf_benchmark

# run each transport
./dist/bin/perf_benchmark 100000 sameloop
./dist/bin/perf_benchmark 100000 inproc
./dist/bin/perf_benchmark 100000 ipc
./dist/bin/perf_benchmark 100000 udp
./dist/bin/perf_benchmark 100000 tcp
```

### Performance reference

Sequential ping-pong, 8-byte payload, Release build, single thread, measured by the `Benchmark` workflow on GitHub Actions runners (absolute values vary by host; see the [Benchmark guide](/guide/benchmark) for the full table):

| Transport | Relative speed | Use case |
|--------|----------|----------|
| SAMELOOP / INPROC | fastest | in-process, zero-copy |
| IPC | about 1.5x slower | local inter-process (Unix socket) |
| UDP | slowest | loss-tolerant (loopback only) |
| TCP | slowest | reliable network RPC |

> Only relative ordering is given here, no absolute numbers: two identically imaged GitHub Actions runners differed by 2.2x on the same code, so any hard-coded figure would be fake. The `Benchmark` workflow records the measuring host (CPU, memory, kernel, load) alongside a median of 5 runs of 100k requests.

See the [Benchmark guide](/guide/benchmark) for details.

## Installation

### System install

```bash
cd build
sudo make install
```

This installs:
- library files to `/usr/local/lib/`
- headers to `/usr/local/include/`
- executables to `/usr/local/bin/`

### Custom install

```bash
cmake -DCMAKE_INSTALL_PREFIX=/path/to/install ..
make
make install
```

### Uninstall

```bash
cd build
sudo make uninstall
```

## Cross-compilation

### To ARM

```bash
# install the cross toolchain
sudo apt-get install -y gcc-arm-linux-gnueabihf

# configure the cross build
cmake -DCMAKE_TOOLCHAIN_FILE=cmake/arm-linux-gnueabihf.cmake ..
make
```

### To Windows

```bash
# install MinGW
sudo apt-get install -y mingw-w64

# configure the cross build
cmake -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake ..
make
```

## Docker build

### Dockerfile

```dockerfile
FROM ubuntu:22.04

RUN apt-get update && apt-get install -y \
    build-essential \
    cmake \
    git \
    libuv1-dev

WORKDIR /app
COPY . .
RUN ./scripts/setup_deps.sh && ./build.sh
```

### Building the image

```bash
docker build -t uvrpc:latest .
```

### Running the container

```bash
docker run -it uvrpc:latest ./dist/bin/uvrpc_tests
```

## Troubleshooting

### Compile errors

**Problem**: libuv headers not found

**Fix**:
```bash
# Ubuntu/Debian
sudo apt-get install libuv1-dev

# macOS
brew install libuv
```

**Problem**: mimalloc not found

**Fix**:
```bash
cd deps/mimalloc
mkdir build && cd build
cmake .. && make
```

### Link errors

**Problem**: libuv library not found

**Fix**:
```bash
cmake -DLIBUV_INSTALL_DIR=/path/to/libuv/build ..
```

**Problem**: mimalloc library not found

**Fix**:
```bash
cmake -DMIMALLOC_INSTALL_DIR=/path/to/mimalloc ..
```

### Runtime errors

**Problem**: shared library not found

**Fix**:
```bash
# add the library path
export LD_LIBRARY_PATH=/usr/local/lib:$LD_LIBRARY_PATH

# or refresh the dynamic linker cache
sudo ldconfig
```

**Problem**: tests time out

**Fix**:
```bash
# raise the test timeout
ctest --timeout 300
```

## Cleaning up

```bash
# remove build artifacts
make clean

# remove everything (including the CMake cache)
rm -rf build

# remove dependency build artifacts
rm -rf deps/*/build
```

## Performance tuning

### Release build

```bash
cmake -DCMAKE_BUILD_TYPE=Release ..
make -j$(nproc)
```

### Link Time Optimization (LTO)

```bash
cmake -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON ..
make -j$(nproc)
```

### About PGO

The project has **no** `UVRPC_ENABLE_PGO` option, and CMake has no profile generation/reuse branches.
PGO must be done by hand in two passes with GCC/Clang's own flags, e.g.:

```bash
# pass 1: instrument to produce a profile
cmake -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS='-fprofile-instr-generate' ..
make -j$(nproc)
LLVM_PROFILE_FILE=uvrpc.profraw ./dist/bin/perf_benchmark 100000 inproc

# pass 2: rebuild with the profile
llvm-profdata merge -sparse uvrpc.profraw -o uvrpc.profdata
cmake -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS='-fprofile-use=uvrpc.profdata' ..
make -j$(nproc)
```

GCC uses `-fprofile-generate` / `-fprofile-use` instead. This path is not covered by CI; it is an
optimization at your own risk, so do not put it in scripts as an official build configuration.

## CI/CD integration

### GitHub Actions

```yaml
name: Build and Test

on: [push, pull_request]

jobs:
  build:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v2
        with:
          submodules: recursive
      - name: Install dependencies
        run: sudo apt-get update && sudo apt-get install -y build-essential cmake libuv1-dev
      - name: Setup dependencies
        run: ./scripts/setup_deps.sh
      - name: Build
        run: ./build.sh
      - name: Test
        run: ./dist/bin/uvrpc_tests
```

### GitLab CI

```yaml
stages:
  - build
  - test

build:
  stage: build
  script:
    - ./scripts/setup_deps.sh
    - ./build.sh
  artifacts:
    paths:
      - dist/

test:
  stage: test
  script:
    - ./dist/bin/uvrpc_tests
```

## Getting help

If you run into trouble building or installing:

1. Check the troubleshooting section of this document
2. Check GitHub Issues: https://github.com/adam-ikari/uvrpc/issues
3. Open a new issue with the detailed error output
