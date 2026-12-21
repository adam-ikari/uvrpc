#!/usr/bin/env bash
# Compile and run every example under docs/api-reference/examples/ against the
# merged archive -- the same way the pages say they were built -- and require
# the loop to close cleanly (examples that own one print "loop close=0").
#
# Run from anywhere after a build: scripts/check_docs_examples.sh
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CC=${CC:-cc}
LIB=$ROOT/dist/lib/libuvrpc_full.a
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

if [ ! -f "$LIB" ]; then
    echo "no $LIB (build first)" >&2
    exit 2
fi

for src in "$ROOT"/docs/api-reference/examples/*.c; do
    name=$(basename "$src" .c)
    extra=""
    case $name in
        codec_roundtrip) extra="-I$ROOT/src -I$ROOT/deps/flatcc/include" ;;
    esac
    "$CC" -std=c11 -D_GNU_SOURCE -I"$ROOT/include" -I"$ROOT/deps/libuv/include" \
        $extra "$src" -o "$OUT/$name" "$LIB" -lpthread -lm -lrt -ldl
    output=$(timeout 60 "$OUT/$name")
    # Examples that own a loop must close it cleanly; the codec one has none.
    if grep -q 'uv_loop_init' "$src" && ! printf '%s\n' "$output" | grep -q 'loop close=0'; then
        echo "FAIL $name: the loop did not close cleanly" >&2
        printf '%s\n' "$output" | tail -3 >&2
        exit 1
    fi
    echo "ok   $name"
done
