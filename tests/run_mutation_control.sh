#!/usr/bin/env bash
# Mutation negative control.
#
# A test that passes proves nothing until a broken version makes it fail. This
# script applies one deliberate mutation at a time to a library source, relinks
# the test binary against the mutated archive, and asserts the named test goes
# RED. A mutation that survives means the test cannot catch that defect.
#
# It edits dist/lib/libuvrpc.a and dist/bin in place, so it backs both up and
# restores them on exit (trap), including after Ctrl-C. Run it only when no
# other build or test is running.
#
# Usage: tests/run_mutation_control.sh [build-dir] [mutation-file]
#
# The mutation file is one entry per line, `#` comments allowed:
#   name|source-file|anchor text|replacement|gtest filter[|test binary]
# The sixth field is optional and defaults to uvrpc_integration_tests; name
# uvrpc_tests for tests that live in the other binary.
# Without it the built-in table below is used.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$ROOT/build-verify}
MUTATION_FILE=${2:-}
# A mutated build can hang instead of failing (measured: dropping the server
# ledger's array update corrupts the heap and the run never returns). Without
# a limit the whole gate waits forever. Override for a slow machine.
MUTATION_TIMEOUT=${MUTATION_TIMEOUT:-300}
# Prefer the checked-in list so new entries are data, not script edits.
if [ -z "$MUTATION_FILE" ] && [ -f "$ROOT/tests/mutations/default.txt" ]; then
    MUTATION_FILE=$ROOT/tests/mutations/default.txt
fi
LIB=$ROOT/dist/lib/libuvrpc.a
BIN=$ROOT/dist/bin
DEFAULT_TEST_BIN=uvrpc_integration_tests
# Every binary a mutation can target: settled before the archive is touched
# and rebuilt by restore(), so whichever one ran last is left intact.
TEST_TARGETS="uvrpc_integration_tests uvrpc_tests"
# A mutation may name a plain C acceptance binary in its sixth field. Those
# take part in the settling and the restore too: a target that is not rebuilt
# after the archive is restored stays linked against the mutated archive.
if [ -f "$MUTATION_FILE" ]; then
    EXTRA_TARGETS=$(awk -F'|' '!/^[[:space:]]*(#|$)/ && NF >= 6 && $6 != "" {print $6}' \
        "$MUTATION_FILE" | sort -u | tr '\n' ' ')
    TEST_TARGETS="$TEST_TARGETS $EXTRA_TARGETS"
fi
TMP=$(mktemp -d /tmp/uvrpc-mutation.XXXXXX)
FLAGS_FILE=$BUILD/CMakeFiles/uvrpc.dir/flags.make

if [ ! -f "$FLAGS_FILE" ] || [ ! -f "$LIB" ]; then
    echo "build the library in $BUILD first" >&2
    exit 2
fi

# Settle the build graph before the archive is touched. If any dependency is
# newer than the archive -- a generated header rewritten by another build
# directory that shares dist/, a stale object -- the build below re-archives
# the library from unmutated sources, silently discarding the mutation and
# reporting it as "survived". Measured: touching
# generated/flatbuffers_common_builder.h turned the first mutation into a
# false red. After this the archive is the newest output and the per-mutation
# build only relinks the test binary.
for target in $TEST_TARGETS; do
    if ! cmake --build "$BUILD" --target "$target" -j4 >/dev/null 2>&1; then
        echo "cannot settle the build in $BUILD" >&2
        exit 2
    fi
done

cp "$LIB" "$TMP/lib_backup.a"

restore() {
    cp "$TMP/lib_backup.a" "$LIB"
    for target in $TEST_TARGETS; do
        rm -f "$BIN/$target"
        cmake --build "$BUILD" --target "$target" -j4 >/dev/null 2>&1 || true
    done
    rm -rf "$TMP"
}
trap restore EXIT

DEFINES=$(sed -n 's/^C_DEFINES = //p' "$FLAGS_FILE")
INCLUDES=$(sed -n 's/^C_INCLUDES = //p' "$FLAGS_FILE")
CFLAGS=$(sed -n 's/^C_FLAGS = //p' "$FLAGS_FILE")

failures=0
survived=0

# name | source file | exact anchor text | replacement | gtest filter
MUTATIONS="
all-size-padding|uvrpc_primitives.c|size_t total_size = sizeof(int) + ctx->total_count * sizeof(size_t);|size_t total_size = sizeof(int) + ctx->total_count * sizeof(size_t) + 1;|Promises.AllRecordsAnEmptyFulfilledPayload
all-input-order|uvrpc_primitives.c|promise_all_slot_t* slot = (promise_all_slot_t*)user_data;|promise_all_slot_t* slot = (promise_all_slot_t*)user_data; slot->index = 0;|Promises.AllLayoutIsPackedInInputOrder
allsettled-size-padding|uvrpc_primitives.c|size_t total_size = sizeof(int) + ctx->total_count * sizeof(uint8_t);|size_t total_size = sizeof(int) + ctx->total_count * sizeof(uint8_t) + 1;|Promises.AllSettledCompletesEvenWhenOneRejects
"

if [ -n "$MUTATION_FILE" ]; then
    if [ ! -f "$MUTATION_FILE" ]; then
        echo "no mutation file at $MUTATION_FILE" >&2
        exit 2
    fi
    MUTATIONS=$(grep -vE '^[[:space:]]*(#|$)' "$MUTATION_FILE")
fi

while IFS='|' read -r name file anchor replacement filter test_target; do
    [ -z "$name" ] && continue
    # A line is not always a unique anchor: the same statement indented one
    # level deeper contains the shallower one as a substring. \n in an anchor
    # or replacement adds the context that tells them apart.
    anchor=${anchor//\\n/$'\n'}
    replacement=${replacement//\\n/$'\n'}
    test_target=${test_target:-$DEFAULT_TEST_BIN}
    TEST_BIN=$BIN/$test_target

    cp "$ROOT/src/$file" "$TMP/$file"
    if ! python3 - "$TMP/$file" "$anchor" "$replacement" <<'PY'
import sys
path, old, new = sys.argv[1], sys.argv[2], sys.argv[3]
text = open(path).read()
if text.count(old) != 1:
    sys.exit(f"anchor occurs {text.count(old)} times, expected exactly 1")
open(path, "w").write(text.replace(old, new))
PY
    then
        echo "SKIP $name: anchor problem"
        failures=$((failures + 1))
        continue
    fi

    cc -c $DEFINES $INCLUDES $CFLAGS "$TMP/$file" -o "$TMP/$file.o" 2>"$TMP/cc.log" || {
        echo "SKIP $name: mutation did not compile"
        sed -n '1,5p' "$TMP/cc.log"
        failures=$((failures + 1))
        continue
    }

    # CMake names archive members after the source, e.g. uvrpc_primitives.c.o.
    ar d "$LIB" "$file.o"
    ar r "$LIB" "$TMP/$file.o"

    mutated_sum=$(md5sum "$LIB" | cut -d' ' -f1)
    rm -f "$TEST_BIN"
    cmake --build "$BUILD" --target "$test_target" -j4 >/dev/null 2>&1

    # The build must have kept the archive as it was: if it re-archived from
    # unmutated objects, the test below would pass for the wrong reason. Say
    # so instead of calling it a surviving mutation.
    if [ ! -x "$TEST_BIN" ] || [ "$(md5sum "$LIB" | cut -d' ' -f1)" != "$mutated_sum" ]; then
        echo "SKIP $name: the build rewrote the mutated archive (stale build graph)"
        failures=$((failures + 1))
        cp "$TMP/lib_backup.a" "$LIB"
        continue
    fi

    run_start=$SECONDS
    timeout "$MUTATION_TIMEOUT" "$TEST_BIN" --gtest_filter="$filter" >"$TMP/out.log" 2>&1
    rc=$?
    took=$((SECONDS - run_start))
    if [ $rc -eq 124 ]; then
        # A hang is a detection, but not a clean one: without this timeout
        # the whole gate (and its CI job) would wait forever, because the
        # test never reaches its own failure. Say so instead of calling it
        # an ordinary red.
        echo "ok   $name: $filter hung and was killed after ${MUTATION_TIMEOUT}s"
    elif [ $rc -eq 0 ]; then
        echo "FAIL $name: mutation survived -- $filter does not detect it (${took}s)"
        survived=$((survived + 1))
    else
        echo "ok   $name: $filter went red (${took}s)"
    fi

    cp "$TMP/lib_backup.a" "$LIB"
done <<< "$MUTATIONS"

echo "mutation control: $survived survived, $failures skipped/problem"
[ $survived -eq 0 ] && [ $failures -eq 0 ]
