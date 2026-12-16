#!/bin/bash

# UVRPC RPC functional test script

echo "=========================================="
echo "  UVRPC RPC functional tests"
echo "=========================================="
echo ""

# Clean up old processes
pkill -f simple_server 2>/dev/null
pkill -f simple_client 2>/dev/null
sleep 1

# Test 1: TCP RPC
echo "Test 1: TCP RPC"
echo "-----------------------------------"

./dist/bin/simple_server tcp://127.0.0.1:5600 2>&1 &
SERVER_PID=$!
sleep 2

if ! kill -0 $SERVER_PID 2>/dev/null; then
    echo "❌ Server failed to start"
    exit 1
fi

echo "✓ Server started (PID: $SERVER_PID)"

timeout 5 ./dist/bin/simple_client tcp://127.0.0.1:5600 2>&1 | grep -E "(Result|exit)"
CLIENT_RESULT=$?

kill $SERVER_PID 2>/dev/null
wait $SERVER_PID 2>/dev/null

if [ $CLIENT_RESULT -eq 0 ]; then
    echo "✓ TCP RPC test passed"
else
    echo "❌ TCP RPC test failed"
fi

echo ""

# Test 2: IPC RPC
echo "Test 2: IPC RPC"
echo "-----------------------------------"

rm -f /tmp/uvrpc_test.sock
./dist/bin/simple_server ipc:///tmp/uvrpc_test.sock 2>&1 &
SERVER_PID=$!
sleep 2

if ! kill -0 $SERVER_PID 2>/dev/null; then
    echo "❌ Server failed to start"
    exit 1
fi

echo "✓ Server started (PID: $SERVER_PID)"

timeout 5 ./dist/bin/simple_client ipc:///tmp/uvrpc_test.sock 2>&1 | grep -E "(Result|exit)"
CLIENT_RESULT=$?

kill $SERVER_PID 2>/dev/null
wait $SERVER_PID 2>/dev/null
rm -f /tmp/uvrpc_test.sock

if [ $CLIENT_RESULT -eq 0 ]; then
    echo "✓ IPC RPC test passed"
else
    echo "❌ IPC RPC test failed"
fi

echo ""

# Test 3: UDP RPC
echo "Test 3: UDP RPC"
echo "-----------------------------------"

./dist/bin/udp_rpc_demo server udp://127.0.0.1:5601 2>&1 &
SERVER_PID=$!
sleep 2

if ! kill -0 $SERVER_PID 2>/dev/null; then
    echo "❌ Server failed to start"
    exit 1
fi

echo "✓ Server started (PID: $SERVER_PID)"

# Judge the client by its exit code, not by scraped text: the demo prints
# lowercase "result:", and the old grep for "(Result|exit)" could never match.
CLIENT_OUT=$(timeout 5 ./dist/bin/udp_rpc_demo client udp://127.0.0.1:5601 2>&1)
CLIENT_RESULT=$?
echo "$CLIENT_OUT" | tail -3

kill $SERVER_PID 2>/dev/null
wait $SERVER_PID 2>/dev/null

if [ $CLIENT_RESULT -eq 0 ]; then
    echo "✓ UDP RPC test passed"
else
    echo "❌ UDP RPC test failed"
fi

echo ""

# Final cleanup
pkill -f simple_server 2>/dev/null
pkill -f udp_rpc_demo 2>/dev/null

echo "=========================================="
echo "  Tests complete"
echo "=========================================="