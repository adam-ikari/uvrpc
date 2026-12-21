#!/usr/bin/env bash
# Release gate in one command: the full suite, a valgrind sample, the hash.
#
# Usage: scripts/release_check.sh [build-dir]
#
# The build directory must already be configured and built (./build.sh). The
# sampled binaries are names under dist/bin; override them with
# RELEASE_CHECK_VALGRIND_BINS="a b c".
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$ROOT/build}
BIN=$ROOT/dist/bin
VALGRIND=${UVRPC_VALGRIND_EXECUTABLE:-valgrind}

if [ ! -f "$BUILD/CTestTestfile.cmake" ]; then
    echo "no configured build at $BUILD (run ./build.sh first)" >&2
    exit 2
fi

# "dirty" means tracked changes; untracked files are usually build artifacts.
HASH=$(git -C "$ROOT" rev-parse --short=12 HEAD)
if ! git -C "$ROOT" diff --quiet || ! git -C "$ROOT" diff --cached --quiet; then
    HASH="$HASH-dirty"
fi

echo "=== ctest ==="
ctest --test-dir "$BUILD" --output-on-failure

echo
echo "=== valgrind sample ==="
# The memcheck label inside the suite is the curated sample; these are extra
# binaries that have no memcheck variant, chosen to be fast.
SAMPLE=${RELEASE_CHECK_VALGRIND_BINS:-"protocol_robustness send_to_target_guard stream_transports"}
clean=0
total=0
for name in $SAMPLE; do
    if [ ! -x "$BIN/$name" ]; then
        echo "  skip $name (not built)"
        continue
    fi
    total=$((total + 1))
    if "$VALGRIND" --quiet --error-exitcode=9 --leak-check=full \
            --show-leak-kinds=definite --errors-for-leak-kinds=definite \
            "$BIN/$name" >/dev/null 2>&1; then
        echo "  ok   $name"
        clean=$((clean + 1))
    else
        echo "  FAIL $name"
    fi
done

echo
echo "=== docs ==="
# The site is part of what is released; a dead link fails its build. Skipped
# when npm or the installed docs dependencies are not there.
if command -v npm >/dev/null 2>&1 && [ -d "$ROOT/docs/node_modules" ]; then
    if (cd "$ROOT/docs" && ./build-docs.sh >/dev/null 2>&1); then
        echo "docs: built"
    else
        echo "docs: BUILD FAILED"
        docs_failed=1
    fi
else
    echo "docs: skipped (no npm or docs/node_modules)"
fi

echo
echo "=== summary ==="
echo "ctest: green"
echo "valgrind sample: $clean/$total clean"
echo "hash: $HASH"

[ "$clean" -eq "$total" ] && [ "${docs_failed:-0}" -eq 0 ]
