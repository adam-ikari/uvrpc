#!/usr/bin/env bash
# Every binary examples/README.md tells the reader to run must exist.
#
# It once indexed 20+ examples that were not there (or not buildable), which
# makes the README worse than no README: the first thing a newcomer runs fails.
#
# Usage: scripts/check_examples_readme.sh [bin-dir] [readme]
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${1:-$ROOT/dist/bin}
README=${2:-$ROOT/examples/README.md}
missing=0

# `./dist/bin/name` in a code block; the template line has a placeholder.
while read -r name; do
    case $name in
        *'<'*|*'>'*) continue ;;
    esac
    if [ ! -x "$BIN/$name" ]; then
        echo "missing example binary: $name (referenced by $README)"
        missing=$((missing + 1))
    elif [ ! -s "$BIN/$name" ]; then
        # An interrupted link leaves a 0-byte file, and make may treat it as
        # up to date afterwards: executable but not runnable.
        echo "empty example binary: $name (relink it; referenced by $README)"
        missing=$((missing + 1))
    fi
done < <(grep -oE 'dist/bin/[A-Za-z0-9_]+' "$README" | sed 's|dist/bin/||' | sort -u)

if [ "$missing" -ne 0 ]; then
    echo "$missing referenced example(s) do not exist in $BIN"
    exit 1
fi
echo "examples README: every referenced binary exists"
