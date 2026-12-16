#!/bin/bash
# Simplified test - only exercises the server handling capacity

set -e

echo "=== Simple Server Capacity Test ==="

# Start server
./dist/bin/simple_server tcp://127.0.0.1:7777 > /tmp/srv.log 2>&1 &
SERVER_PID=$!
sleep 2

# Send single request
echo "Sending single request..."
./dist/bin/simple_client tcp://127.0.0.1:7777 echo 2>&1 | tail -5

# Check server logs
echo ""
echo "Server logs:"
tail -10 /tmp/srv.log

# Cleanup
kill $SERVER_PID 2>/dev/null
sleep 1

echo ""
echo "Total requests handled:"
# Count one "Received ... request" line per request, not a log phrase that no
# longer exists ("Looking for handler" reported 0) and not every [HANDLER]
# line (the handler logs twice per request).
grep -c "\[HANDLER\] Received" /tmp/srv.log || true