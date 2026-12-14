#!/usr/bin/env bash
# Smoke gate for examples that split client and server into separate programs.
# Unlike smoke_test.sh these need a live peer; start it, wait for the port, run
# the client, then tear it down. Stale listeners from a previous run make the
# server fail to bind, so the script fails loudly instead of testing the wrong
# process.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${UVRPC_BIN_DIR:-$ROOT/dist/bin}
LOG_DIR=/tmp/uvrpc-paired-smoke
mkdir -p "$LOG_DIR"

failures=0
passed=0
server_pids=""

wait_port() {
    local port=$1 i
    for i in $(seq 1 100); do
        if (exec 3<>"/dev/tcp/127.0.0.1/$port") 2>/dev/null; then
            exec 3<&- 3>&-
            return 0
        fi
        sleep 0.05
    done
    return 1
}

start_server() {
    local name=$1 port=$2
    "$BIN/$name" >"$LOG_DIR/$name.log" 2>&1 &
    server_pids="$server_pids $!"
    if ! wait_port "$port"; then
        echo "FAIL $name: port $port never opened"
        echo "    $(tail -3 "$LOG_DIR/$name.log")"
        failures=$((failures + 1))
    fi
}

stop_servers() {
    for pid in $server_pids; do
        kill "$pid" 2>/dev/null || true
    done
    wait 2>/dev/null || true
    server_pids=""
}

run_client() {
    local name=$1 marker=$2
    ASAN_OPTIONS=detect_leaks=0 timeout -k 1 25 "$BIN/$name" </dev/null >"$LOG_DIR/$name.log" 2>&1
    local rc=$?
    if [ "$rc" -ne 0 ]; then
        echo "FAIL $name: exit $rc"
        tail -8 "$LOG_DIR/$name.log" | sed 's/^/    /'
        failures=$((failures + 1))
    elif [ -n "$marker" ] && ! grep -qF "$marker" "$LOG_DIR/$name.log"; then
        echo "FAIL $name: missing '$marker'"
        tail -8 "$LOG_DIR/$name.log" | sed 's/^/    /'
        failures=$((failures + 1))
    else
        passed=$((passed + 1))
    fi
}

# Generated KV service, one server one client.
start_server kv_server 5555
run_client kv_client "0 failure(s)"
stop_servers

# Two generated services on two ports; the client talks to both.
start_server shop_inventory_server 7101
start_server shop_audit_server 7102
run_client shop_client "0 failure(s)"
stop_servers

# General server used by the hand-written demos. Only demos whose payload
# matches its echo/add handlers belong here; typed FlatBuffers demos need their
# own generated service and are deliberately not in this group.
start_server simple_server 5555
run_client primitives_demo "All Demos Complete"
run_client flatbuffers_simple_demo "Demo Complete"
stop_servers

echo "paired examples smoke: $passed passed, $failures failed"
[ "$failures" -eq 0 ]
