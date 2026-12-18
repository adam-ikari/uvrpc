#!/bin/bash
# Manual entry point for the full test suite: delegate to ctest.
#
# This script used to keep its own list of suites and binaries (boundary,
# stream, integration) and it drifted from what the build actually produces:
# it looked for binaries under tests/unit while CMake writes them to dist/bin,
# invoked run_stream_tests.sh without the ./, and re-ran tests ctest already
# knows about. Every one of those was a second copy of the truth, and the copy
# nobody rebuilds is the one that goes stale.
#
# ctest is the copy the build maintains, so this runs that instead of
# restating it. Configure a build with -DUVRPC_BUILD_TESTS=ON first.
#
# Usage: tests/run_all_tests.sh [build-dir] [ctest args...]
#        tests/run_all_tests.sh build -R boundary --output-on-failure
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$ROOT/build}
if [ $# -gt 0 ]; then
    shift
fi

if [ ! -f "$BUILD/CTestTestfile.cmake" ]; then
    echo "no configured tests in $BUILD (run cmake with -DUVRPC_BUILD_TESTS=ON)" >&2
    exit 2
fi

exec ctest --test-dir "$BUILD" --output-on-failure "$@"
