#!/usr/bin/env bash
# Line coverage for src/ over the whole test suite.
#
# CI has no coverage job; this is the local recipe. Like every build here it
# writes into the shared dist/, so it ends by saying how to get back to the
# default configuration.
#
# Usage: scripts/coverage.sh [build-dir]   (default: build-cov)
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$ROOT/build-cov}
JOBS=$(nproc 2>/dev/null || echo 4)

command -v lcov >/dev/null || { echo "lcov is required" >&2; exit 2; }

if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_C_FLAGS="--coverage -O0 -g"
fi

# Every build directory shares dist/, and make only compares timestamps:
# clearing the archives is what forces this configuration's library to be
# rebuilt instead of silently reusing another one's.
rm -f "$ROOT/dist/lib/libuvrpc.a" "$ROOT/dist/lib/libuvrpc_full.a" "$ROOT/dist/lib/libuvrpc.so"*
cmake --build "$BUILD" -j"$JOBS"

# Counters from an older build would be mixed into the report.
find "$BUILD" -name '*.gcda' -delete

# The memcheck variants rerun the same binaries under valgrind; they add time,
# not coverage.
ctest --test-dir "$BUILD" -LE memcheck --output-on-failure

INFO=$BUILD/coverage.info
lcov --capture --directory "$BUILD" --output-file "$INFO" --ignore-errors gcov,source
lcov --extract "$INFO" "$ROOT/src/*" --output-file "$INFO.src" --ignore-errors unused
echo
lcov --list "$INFO.src" | tail -n +4
rm -f "$INFO" "$INFO.src"

echo
echo "dist/ now holds this configuration's binaries. Rebuild the default one to get back:"
echo "  rm -f dist/lib/libuvrpc.a && cmake --build build -j$JOBS"
