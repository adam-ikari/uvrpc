#!/usr/bin/env bash
# Smoke gate for the self-contained examples. These demos own both ends (or no
# network at all), so a hang here is a real regression: most of them used to
# block forever in uv_run(UV_RUN_DEFAULT) because a connected client keeps the
# loop referenced. A marker turns "did not crash" into an observed result.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${UVRPC_BIN_DIR:-$ROOT/dist/bin}
LOG_DIR=/tmp/uvrpc-example-smoke
mkdir -p "$LOG_DIR"

failures=0
passed=0

# name|must-contain
CASES="
allocator_demo|
async_await_demo|
async_chain_demo|
concurrent_demo|
debug_test|
gateway_demo|
log_service_demo|
log_simple_demo|
loop_injection_example|Response: Hello from injected loop!
minimal_gateway|gateway: quad(10) -> 40 (expected 40) OK
msgid_demo|
sameloop_rpc_demo|
scenario_1_simple_request_response|Result: 30
scenario_2_streaming_data_transfer|Transfer complete
scenario_3_oneway_logging|Demo Complete
scenario_4_broadcast_mode|Demo Complete
scenario_5_mixed_mode_api|Demo Complete
simple_inproc|
simple_stream_dsl|
stream_api_demo|
stream_dsl_demo|
streaming_demo|
test_10_requests|Result: PASS
test_multi_services|
test_primitives_simple|
test_promise_basic|
test_promise_combinators|
test_promise_race_debug|
test_promise_race_only|
test_promise_race_simple|
test_sameloop|
test_sameloop_multiclient|
test_sameloop_recursion|
test_sameloop_stress|
test_semaphore|
test_semaphore2|
test_simple_server|
uvasync_demo|All demos completed!
uvasync_minimal_test|
uvbus_demo|
uvbus_simple_test|
uvbus_standalone_test|Successfully received echo response!
"

while IFS='|' read -r name marker; do
    [ -z "$name" ] && continue
    log="$LOG_DIR/$name.log"
    if [ ! -x "$BIN/$name" ]; then
        echo "FAIL $name: no executable at $BIN/$name"
        failures=$((failures + 1))
        continue
    fi
    ASAN_OPTIONS=detect_leaks=0 timeout -k 1 10 "$BIN/$name" </dev/null >"$log" 2>&1
    rc=$?
    if [ "$rc" -ne 0 ]; then
        echo "FAIL $name: exit $rc"
        tail -8 "$log" | sed 's/^/    /'
        failures=$((failures + 1))
        continue
    fi
    if [ -n "$marker" ] && ! grep -qF "$marker" "$log"; then
        echo "FAIL $name: missing '$marker'"
        tail -8 "$log" | sed 's/^/    /'
        failures=$((failures + 1))
        continue
    fi
    passed=$((passed + 1))
done <<< "$CASES"

echo "examples smoke: $passed passed, $failures failed"
[ "$failures" -eq 0 ]
