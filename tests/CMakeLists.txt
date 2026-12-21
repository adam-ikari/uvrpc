# UVRPC Unit Tests CMakeLists.txt

# valgrind cannot run an ASan-linked binary ("ASan runtime does not come
# first in initial library list"): it segfaults before the test body starts.
# The CI ASan job does not install valgrind, so these variants never register
# there; skip them locally too when the build is sanitized, so a full ASan
# ctest run means the same thing locally as it does in CI.
if(CMAKE_C_FLAGS MATCHES "-fsanitize" OR CMAKE_EXE_LINKER_FLAGS MATCHES "-fsanitize")
    set(UVRPC_SANITIZING TRUE)
else()
    set(UVRPC_SANITIZING FALSE)
endif()

# Enable testing
enable_testing()

# GTest paths (built from submodule)
set(GTEST_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../deps/gtest)
set(GTEST_INCLUDE_DIR ${GTEST_ROOT}/googletest/include)
set(GTEST_LIBRARY_DIR ${GTEST_ROOT}/build/lib)

# Find GTest
set(GTEST_LIBRARY ${GTEST_LIBRARY_DIR}/libgtest.a)
set(GTEST_MAIN_LIBRARY ${GTEST_LIBRARY_DIR}/libgtest_main.a)

# Verify GTest exists
if(NOT EXISTS ${GTEST_LIBRARY})
    message(FATAL_ERROR "GTest library not found at ${GTEST_LIBRARY}. Please run ./scripts/setup_deps.sh first.")
endif()

# Unit tests (no libuv dependency)
add_executable(uvrpc_tests
    unit/test_allocator.cpp
    unit/test_flatbuffers.cpp
    unit/test_msgid.cpp
    unit/test_client.cpp
    unit/test_server.cpp
    unit/test_config.cpp
    unit/test_strerror.cpp
)

# Integration tests (require libuv)
add_executable(uvrpc_integration_tests
    unit/test_async.cpp
    unit/test_primitives.cpp
    unit/test_combinators.cpp
    unit/test_retry.cpp
    unit/test_uvbus.cpp
    unit/test_context.cpp
    unit/test_server_context.cpp
    unit/test_client_context.cpp
    unit/test_client_retry.cpp
    unit/test_client_concurrency.cpp
    unit/test_client_guards.cpp
    unit/test_server_stats.cpp
    unit/test_server_response.cpp
)

# Link against UVRPC library
target_link_libraries(uvrpc_tests
    uvrpc
    ${GTEST_LIBRARY}
    ${GTEST_MAIN_LIBRARY}
    pthread
    m
    rt
)

# Link integration tests against UVRPC library
target_link_libraries(uvrpc_integration_tests
    uvrpc
    ${GTEST_LIBRARY}
    ${GTEST_MAIN_LIBRARY}
    pthread
    m
    rt
)

# Add include directories for unit tests
target_include_directories(uvrpc_tests
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../generated
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/uthash/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/mimalloc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/libuv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/flatcc/include
    ${GTEST_INCLUDE_DIR}
)

# Add include directories for integration tests
target_include_directories(uvrpc_integration_tests
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../generated
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/uthash/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/mimalloc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/libuv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/flatcc/include
    ${GTEST_INCLUDE_DIR}
)

# Register unit tests with CTest
include(GoogleTest)

# TSan cannot start under this host's ASLR entropy ("unexpected memory
# mapping"); setarch -R runs the binary with ASLR disabled. Discovery runs the
# test binary at build time, so the launcher has to be a property of the
# target, not just of the ctest invocation.
if(UVRPC_SANITIZING AND CMAKE_C_FLAGS MATCHES "-fsanitize=thread")
    set_target_properties(uvrpc_tests uvrpc_integration_tests PROPERTIES
        TEST_LAUNCHER "setarch;${CMAKE_SYSTEM_PROCESSOR};-R")
endif()

gtest_discover_tests(uvrpc_tests PROPERTIES TIMEOUT 60)

# Register integration tests with CTest
gtest_discover_tests(uvrpc_integration_tests PROPERTIES TIMEOUT 60)

# UVBus C tests (pure C, no GTest dependency)
add_executable(uvbus_test
    uvbus_test.c
)

target_link_libraries(uvbus_test
    uvrpc
    pthread
    m
    rt
)

target_include_directories(uvbus_test
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../generated
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/uthash/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/mimalloc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/libuv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/flatcc/include
)

# UVBus simple test
add_executable(uvbus_simple_test
    uvbus_simple_test.c
)

target_link_libraries(uvbus_simple_test
    uvrpc
    pthread
    m
    rt
)

target_include_directories(uvbus_simple_test
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../generated
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/uthash/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/mimalloc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/libuv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/flatcc/include
)

# UVBus broadcast test
add_executable(uvbus_broadcast_test
    uvbus_broadcast_test.c
)

target_link_libraries(uvbus_broadcast_test
    uvrpc
    pthread
    m
    rt
)

target_include_directories(uvbus_broadcast_test
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../generated
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/uthash/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/mimalloc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/libuv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/flatcc/include
)

add_test(NAME uvbus_broadcast_tests COMMAND uvbus_broadcast_test)
set_tests_properties(uvbus_broadcast_tests PROPERTIES TIMEOUT 60)

# Register C tests with CTest
add_test(NAME uvbus_unit_tests COMMAND uvbus_test)
add_test(NAME uvbus_simple_test COMMAND uvbus_simple_test)
set_tests_properties(uvbus_unit_tests uvbus_simple_test PROPERTIES TIMEOUT 60)

# The two in-process transports must agree on what uvbus_send() means from a
# server. SAMELOOP implemented only the client direction and dereferenced NULL
# when a server used it; nothing caught that because the examples covering it
# were not in the suite.
add_executable(inproc_send_direction_test
    inproc_send_direction_test.c
)

target_link_libraries(inproc_send_direction_test
    uvrpc
    pthread
    m
    rt
)

target_include_directories(inproc_send_direction_test
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME inproc_send_direction COMMAND inproc_send_direction_test)
set_tests_properties(inproc_send_direction PROPERTIES TIMEOUT 60)

# A request whose response never arrives must end, with an error the
# application can tell apart from any other. Without a deadline the
# pending-callback slot is only released when a response arrives, so a lost
# datagram on UDP consumes it permanently.
add_executable(call_timeout_test
    call_timeout_test.c
)

target_link_libraries(call_timeout_test
    uvrpc
    pthread
    m
    rt
)

target_include_directories(call_timeout_test
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME call_timeout COMMAND call_timeout_test)
set_tests_properties(call_timeout PROPERTIES TIMEOUT 30)

# Acceptance scenarios. Each file is one scenario so it can be run, read and
# debugged on its own, and each asserts something an application would notice
# breaking -- not just that a call returned 0.
add_executable(span_invariance
    acceptance/span_invariance.c
)

target_link_libraries(span_invariance
    uvrpc
    pthread
    m
    rt
)

target_include_directories(span_invariance
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

# Protocol robustness: a peer that can connect must not be able to kill the
# process. Frames whose length is legal but whose payload is not a valid
# FlatBuffers root used to reach the reader and take it out of bounds.
add_executable(protocol_robustness
    acceptance/protocol_robustness.c
)

target_link_libraries(protocol_robustness
    uvrpc
    pthread
    m
    rt
)

target_include_directories(protocol_robustness
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

# Backpressure: the three limits fail fast, name themselves, consume nothing,
# and give the resource back once the in-flight work drains. Needs TCP -- on
# loopback the response completes inline, so no limit is ever reached.
add_executable(backpressure
    acceptance/backpressure.c
)

target_link_libraries(backpressure
    uvrpc
    pthread
    m
    rt
)

target_include_directories(backpressure
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME protocol_robustness COMMAND protocol_robustness)
# Releasing an endpoint while it still owes work, and a peer disappearing
# mid-response. The existing transport_lifetime test covers only the uvbus
# layer, only loopback transports, and only with nothing in flight.
add_executable(inflight_lifetime
    acceptance/inflight_lifetime.c
)

target_link_libraries(inflight_lifetime
    uvrpc
    pthread
    m
    rt
)

target_include_directories(inflight_lifetime
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME backpressure COMMAND backpressure)
# Payload boundaries: what round-trips byte-identical, and that every socket
# transport draws the line in the same place now that frames are verified.
# The boundary-value suite had a main() and a binary committed months ago but
# no build target, so nothing had compiled or run it since.
add_executable(boundary_values
    unit/test_boundary_values.c
)

target_link_libraries(boundary_values
    uvrpc
    pthread
    m
    rt
)

target_include_directories(boundary_values
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME boundary_values COMMAND boundary_values)
set_tests_properties(boundary_values PROPERTIES LABELS "unit" TIMEOUT 120)

# "Zero mutable globals" is the first design constraint, and it has been broken
# before. This test reads the compiled objects so the claim is checked rather
# than asserted in prose; the object list is passed in because only the build
# system knows where they are.
add_executable(no_globals acceptance/no_globals.c)

target_link_libraries(no_globals pthread m rt)

target_include_directories(no_globals
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

add_test(NAME no_globals
    COMMAND no_globals $<TARGET_OBJECTS:uvrpc>
)
set_tests_properties(no_globals PROPERTIES LABELS "invariant" TIMEOUT 60)

# The uvrpcc parser tests are a separate CI step today, so a local ctest
# silently skipped them. Run them here when pytest is importable.
if(UVRPC_DSL_PYTHON)
    execute_process(
        COMMAND ${UVRPC_DSL_PYTHON} -c "import pytest"
        RESULT_VARIABLE _uvrpc_pytest_missing
        OUTPUT_QUIET ERROR_QUIET)
    if(_uvrpc_pytest_missing EQUAL 0)
        add_test(NAME python_parser_tests
            COMMAND ${UVRPC_DSL_PYTHON} -m pytest tests/python -q)
        set_tests_properties(python_parser_tests PROPERTIES
            LABELS "unit"
            TIMEOUT 120
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    endif()
endif()

# The API reference index must list exactly what the public headers declare.
# The script exists; running it by hand was the only thing keeping the two in
# sync, so make it a gate.
if(UVRPC_DSL_PYTHON)
    add_test(NAME api_index_check
        COMMAND ${UVRPC_DSL_PYTHON} ${CMAKE_SOURCE_DIR}/scripts/check_api_index.py)
    set_tests_properties(api_index_check PROPERTIES LABELS "invariant" TIMEOUT 60)
endif()

# These two, like the boundary suite below, had a main() and no build target.
# Unlike that one they were not broken -- they compile, link and pass as they
# stand, which means 46 assertions had been sitting unrun for months simply
# because nothing built them.
add_executable(boundary_simple unit/test_boundary_simple.c)

target_link_libraries(boundary_simple
    uvrpc
    pthread
    m
    rt
)

target_include_directories(boundary_simple
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME boundary_simple COMMAND boundary_simple)
set_tests_properties(boundary_simple PROPERTIES LABELS "unit" TIMEOUT 120)

add_executable(stream_response unit/test_stream_response.c)

target_link_libraries(stream_response
    uvrpc
    pthread
    m
    rt
)

target_include_directories(stream_response
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME stream_response COMMAND stream_response)
set_tests_properties(stream_response PROPERTIES LABELS "unit" TIMEOUT 120)

add_executable(payload_bounds
    acceptance/payload_bounds.c
)

target_link_libraries(payload_bounds
    uvrpc
    pthread
    m
    rt
)

target_include_directories(payload_bounds
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

# Failure modes: a request that cannot succeed must fail legibly. The unknown
# -method case is the sharp one -- an error used to reach the caller as a
# successful result holding the error's own bytes.
add_executable(failure_modes
    acceptance/failure_modes.c
)

target_link_libraries(failure_modes
    uvrpc
    pthread
    m
    rt
)

target_include_directories(failure_modes
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME failure_modes COMMAND failure_modes)
set_tests_properties(failure_modes PROPERTIES
    LABELS "acceptance"
    TIMEOUT 120)

add_test(NAME payload_bounds COMMAND payload_bounds)
set_tests_properties(payload_bounds PROPERTIES
    LABELS "acceptance"
    TIMEOUT 120)

add_test(NAME inflight_lifetime COMMAND inflight_lifetime)
set_tests_properties(inflight_lifetime PROPERTIES
    LABELS "acceptance"
    TIMEOUT 90)

set_tests_properties(backpressure PROPERTIES
    LABELS "acceptance"
    TIMEOUT 90)

set_tests_properties(protocol_robustness PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60)

add_test(NAME span_invariance COMMAND span_invariance)


set_tests_properties(span_invariance PROPERTIES
    LABELS "acceptance"
    TIMEOUT 30)

# The blocking await, across all five transports. It pumps the loop while it
# waits, so the transport decides whether the wait ends: the loopback pair hold
# no socket and behaved correctly by accident, while TCP held a referenced
# handle and never returned at all. Only a cross-transport scenario catches
# that -- the async demos all run on INPROC.
add_executable(await_span
    acceptance/await_span.c
)

target_link_libraries(await_span
    uvrpc
    pthread
    m
    rt
)

target_include_directories(await_span
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME await_span COMMAND await_span)
set_tests_properties(await_span PROPERTIES
    LABELS "acceptance"
    TIMEOUT 90)

# Promise lifetime: the combined promise the blocking combinators build, and the
# struct uvrpc_promise_destroy() releases, both hold a libuv handle, and a
# handle is only given back once the loop has run the close uv_close() queues.
# Two of the three defects this pins are invisible to a plain run -- destroy()
# reads freed memory that is usually still mapped, and a 24-byte context leak
# crashes nothing -- so the memcheck entry is the one that carries them. The
# plain entry exists because the third defect segfaults outright, which is the
# cheaper signal when it is available.
add_executable(promise_lifetime
    acceptance/promise_lifetime.c
)

target_link_libraries(promise_lifetime
    uvrpc
    pthread
    m
    rt
)

target_include_directories(promise_lifetime
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME promise_lifetime COMMAND promise_lifetime)
set_tests_properties(promise_lifetime PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60)

# --error-exitcode, so valgrind's findings fail the test rather than print and
# pass. errors-for-leak-kinds=definite: this file hands every allocation back,
# but "still reachable" at exit is normal for libuv's own bookkeeping and would
# make the entry fail forever. Leak check is full so the losing report names the
# allocating frame.
find_program(UVRPC_VALGRIND_EXECUTABLE valgrind)
if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME promise_lifetime_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:promise_lifetime>
    )
    set_tests_properties(promise_lifetime_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# Freeing a client has to outlive the closes it queues: uvrpc_client_free()
# walks into uvasync_scheduler_destroy(), which closes two uv_async_t handles
# embedded in the scheduler's own block and then hands the block back. The
# closes only run on a later loop turn, so they read memory that has already
# been freed. Nothing crashes -- the block is still mapped -- so the plain entry
# cannot see it and exists only to keep the transport/teardown path honest. The
# memcheck entry is the one that catches the defect.
add_executable(client_teardown
    acceptance/client_teardown.c
)

target_link_libraries(client_teardown
    uvrpc
    pthread
    m
    rt
)

target_include_directories(client_teardown
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME client_teardown COMMAND client_teardown)
set_tests_properties(client_teardown PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME client_teardown_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:client_teardown>
    )
    set_tests_properties(client_teardown_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# A server that never managed to listen still has to be freeable. tcp_listen()
# and ipc_listen() queue a close on a handle inside their own struct and then
# free that struct, on the error paths only -- realloc, bind, listen, accept and
# read_start failures, none of which an ordinary test can reach. Two of them are
# provable without fault injection (a port already held, a socket path in a
# directory that does not exist), and this covers both. Plain entry documents
# the contract; memcheck entry is the gate.
add_executable(listen_failure
    acceptance/listen_failure.c
)

target_link_libraries(listen_failure
    uvrpc
    pthread
    m
    rt
)

target_include_directories(listen_failure
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME listen_failure COMMAND listen_failure)
set_tests_properties(listen_failure PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME listen_failure_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:listen_failure>
    )
    set_tests_properties(listen_failure_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# A host that is not an IPv4 literal used to become 0.0.0.0: uv_ip4_addr()
# zeroes the sockaddr and fails, and the failure was discarded -- so a server
# with a typo'd address bound the wildcard and reported success, and a client
# silently connected to loopback. All four entry points (TCP/UDP x listen/
# connect) now refuse it, and this pins each refusal plus the teardown that
# follows it.
add_executable(address_validation
    acceptance/address_validation.c
)

target_link_libraries(address_validation
    uvrpc
    pthread
    m
    rt
)

target_include_directories(address_validation
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME address_validation COMMAND address_validation)
set_tests_properties(address_validation PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME address_validation_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:address_validation>
    )
    set_tests_properties(address_validation_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# A client that disconnects has to stop counting. uvrpc_server_get_client_count()
# was a high-water mark, and the max_clients gate rides on the same number, so a
# server started with max_clients = 1 took one client for the rest of its life --
# every later client was refused with UVRPC_ERROR_MAX_CLIENTS while nothing else
# was connected. No transport reported the loss: TCP and IPC read a closed
# connection, reported an error, and did nothing else; INPROC and SAMELOOP pruned
# their own table and stopped there. Four rounds of connect/call/disconnect, one
# per transport; the first round passes either way, which is the point.
add_executable(client_churn
    acceptance/client_churn.c
)

target_link_libraries(client_churn
    uvrpc
    pthread
    m
    rt
)

target_include_directories(client_churn
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME client_churn COMMAND client_churn)
set_tests_properties(client_churn PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME client_churn_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:client_churn>
    )
    set_tests_properties(client_churn_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# A UDP server has to tell its clients apart. uvbus's UDP transport hands the
# RPC layer the address it just read the datagram from, which libuv builds in a
# stack local to uv__udp_recvmsg() -- so the pointer dies with that frame, and
# every peer from every datagram compares equal to the first one recorded. The
# count is public API and max_clients is enforced against it. Two clients, both
# served, have to be counted as two.
add_executable(udp_client_identity
    acceptance/udp_client_identity.c
)

target_link_libraries(udp_client_identity
    uvrpc
    pthread
    m
    rt
)

target_include_directories(udp_client_identity
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME udp_client_identity COMMAND udp_client_identity)
set_tests_properties(udp_client_identity PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# Direct invariant: all three frame encoders must produce an 8-byte-aligned
# payload pointer, so a handler can read int64/double fields through typed
# pointers. Complements udp_payload_alignment, which pins the transport side.
add_executable(frame_payload_alignment
    acceptance/frame_payload_alignment.c
)
target_link_libraries(frame_payload_alignment
    uvrpc
    pthread
    m
    rt
)
target_include_directories(frame_payload_alignment
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
add_test(NAME frame_payload_alignment COMMAND frame_payload_alignment)
set_tests_properties(frame_payload_alignment PROPERTIES
    LABELS "acceptance"
    TIMEOUT 30
)

# The encoder 8-byte-aligns nested payload vectors to the frame start, but a
# raw libuv UDP receive buffer becomes only 4-byte aligned after its length
# prefix. The transport must copy the frame into an aligned buffer before the
# RPC layer hands req->params to a handler that reads 64-bit fields.
add_executable(udp_payload_alignment
    acceptance/udp_payload_alignment.c
)

target_link_libraries(udp_payload_alignment
    uvrpc
    pthread
    m
    rt
)

target_include_directories(udp_payload_alignment
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME udp_payload_alignment COMMAND udp_payload_alignment)
set_tests_properties(udp_payload_alignment PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# A UDP server must drop peers that went quiet, and hand the same stable
# client_ctx slot to a later peer. Without expiry, one idle client pins the
# RPC-layer count forever and max_clients rejects every later client.
add_executable(udp_frame_guards
    acceptance/udp_frame_guards.c
)

target_link_libraries(udp_frame_guards
    uvrpc
    pthread
    m
    rt
)

target_include_directories(udp_frame_guards
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_executable(udp_peer_expiry
    acceptance/udp_peer_expiry.c
)

target_link_libraries(udp_peer_expiry
    uvrpc
    pthread
    m
    rt
)

target_include_directories(udp_peer_expiry
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME udp_peer_expiry COMMAND udp_peer_expiry)
set_tests_properties(udp_peer_expiry PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# A UDP peer that found the transport table full has no identity to hand up.
# Storing the NULL it passes instead makes a ledger entry nothing can remove,
# and max_clients is enforced against that ledger.
add_executable(udp_full_table
    acceptance/udp_full_table.c
)

target_link_libraries(udp_full_table
    uvrpc
    pthread
    m
    rt
)

target_include_directories(udp_full_table
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME udp_full_table COMMAND udp_full_table)
set_tests_properties(udp_full_table PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

add_test(NAME udp_frame_guards COMMAND udp_frame_guards)
set_tests_properties(udp_frame_guards PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# Same alignment contract, exercised on all five transports. A table row is
# all a new transport needs to join the matrix.
add_executable(transport_payload_alignment
    acceptance/transport_payload_alignment.c
)

target_link_libraries(transport_payload_alignment
    uvrpc
    pthread
    m
    rt
)

target_include_directories(transport_payload_alignment
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME transport_payload_alignment COMMAND transport_payload_alignment)
set_tests_properties(transport_payload_alignment PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# uvbus_send_to() passes its target straight down, so each transport owns the
# check that it is usable. Four of the five made it; SAMELOOP dereferenced the
# target instead. Pinned on all five at once, so a transport added later cannot
# quietly drop it.
add_executable(send_to_target_guard
    acceptance/send_to_target_guard.c
)

target_link_libraries(send_to_target_guard
    uvrpc
    pthread
    m
    rt
)

target_include_directories(send_to_target_guard
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME send_to_target_guard COMMAND send_to_target_guard)
set_tests_properties(send_to_target_guard PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# A broadcast callback runs inline. Disconnecting a client from inside it
# must not make the delivery loop skip the remaining clients (SAMELOOP walked
# the live array) or read a freed block (INPROC's snapshot held raw pointers).
add_executable(broadcast_callback_disconnect
    acceptance/broadcast_callback_disconnect.c
)

target_link_libraries(broadcast_callback_disconnect
    uvrpc
    pthread
    m
    rt
)

target_include_directories(broadcast_callback_disconnect
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME broadcast_callback_disconnect COMMAND broadcast_callback_disconnect)
set_tests_properties(broadcast_callback_disconnect PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# Overrunning the TCP read buffer closes the connection. That close must do
# the same bookkeeping as every other one, or the RPC ledger keeps the client
# forever and the transport table keeps a freed pointer.
add_executable(read_buffer_overflow
    acceptance/read_buffer_overflow.c
)

target_link_libraries(read_buffer_overflow
    uvrpc
    pthread
    m
    rt
)

target_include_directories(read_buffer_overflow
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME read_buffer_overflow COMMAND read_buffer_overflow)
set_tests_properties(read_buffer_overflow PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# The overflow close frees a 256 KB client block through a chain of queued
# callbacks: a leak or a read of the freed block there is invisible to the
# plain run. Valgrind is what makes the teardown half an actual gate.
if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME read_buffer_overflow_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:read_buffer_overflow>
    )
    set_tests_properties(read_buffer_overflow_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# A task that settles after its scheduler was destroyed. Its completion runs
# on the scheduler's block, so the close callback must not release that block
# while a task is outstanding. The plain run usually survives (the block is
# still mapped); valgrind is what makes it a gate.
add_executable(scheduler_destroy_pending
    acceptance/scheduler_destroy_pending.c
)

target_link_libraries(scheduler_destroy_pending
    uvrpc
    pthread
    m
    rt
)

target_include_directories(scheduler_destroy_pending
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME scheduler_destroy_pending COMMAND scheduler_destroy_pending)
set_tests_properties(scheduler_destroy_pending PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME scheduler_destroy_pending_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:scheduler_destroy_pending>
    )
    set_tests_properties(scheduler_destroy_pending_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# Streamed responses over the socket transports: INPROC covers the semantics,
# these cover the framing of the many-response path.
add_executable(stream_transports
    acceptance/stream_transports.c
)

target_link_libraries(stream_transports
    uvrpc
    pthread
    m
    rt
)

target_include_directories(stream_transports
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME stream_transports COMMAND stream_transports)
set_tests_properties(stream_transports PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME stream_transports_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:stream_transports>
    )
    set_tests_properties(stream_transports_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# The INPROC half of this test is a use-after-free: the plain run reads the
# freed block without noticing. Only a checking tool sees it, so the case is
# only a regression gate when valgrind runs it.
if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME broadcast_callback_disconnect_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:broadcast_callback_disconnect>
    )
    set_tests_properties(broadcast_callback_disconnect_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 120)
endif()

# uvbus_send(), uvbus_send_to() and uvbus_broadcast() pass their payload
# straight down, and the transports that build a frame out of it read `size`
# bytes from it. IPC, INPROC and SAMELOOP rejected an empty payload; TCP and
# UDP read from an address that does not exist. Guarded at the entry points,
# and pinned on all five transports for all three slots.
add_executable(payload_guard
    acceptance/payload_guard.c
)

target_link_libraries(payload_guard
    uvrpc
    pthread
    m
    rt
)

target_include_directories(payload_guard
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME payload_guard COMMAND payload_guard)
set_tests_properties(payload_guard PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

# A connect refused synchronously has to give back the reference it took for
# its callback. SAMELOOP fills a fixed 64-entry table, so the 65th connect is
# refused from inside uvbus_connect() and no callback ever runs to drop the
# hold -- uvrpc_client_free() then stops one short and the client is never
# destroyed, with its scheduler's handle left on the loop. Same shape in
# uvrpc_client_connect_with_callback(). The plain entry catches that handle via
# uv_loop_close(); the memcheck entry reports the block itself and is the gate.
add_executable(connect_refund
    acceptance/connect_refund.c
)

target_link_libraries(connect_refund
    uvrpc
    pthread
    m
    rt
)

target_include_directories(connect_refund
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME connect_refund COMMAND connect_refund)
set_tests_properties(connect_refund PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME connect_refund_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:connect_refund>
    )
    set_tests_properties(connect_refund_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# Closing the door on a client -- whether the server is full or has been stopped
# -- has to reach that client as a refusal, and must not disturb the clients
# already in. One table entry per transport per reason. The stopped case is
# also where uvrpc_server_stop() stops being a flag nothing reads.
add_executable(refusals
    acceptance/refusals.c
)

target_link_libraries(refusals
    uvrpc
    pthread
    m
    rt
)

target_include_directories(refusals
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

# Arm a synchronous send refusal for the retry case without touching a transport.
target_link_options(refusals PRIVATE
    -Wl,--wrap=uvbus_send
)

add_test(NAME refusals COMMAND refusals)
set_tests_properties(refusals PROPERTIES
    LABELS "acceptance"
    TIMEOUT 120
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME refusals_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:refusals>
    )
    set_tests_properties(refusals_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 600)
endif()

# Teardown arrives from more than one direction -- a bus disconnect and the
# transport's own free both reach it -- and a handle uv_close()d twice takes the
# process down inside libuv. Every transport, released server-first,
# client-first, disconnected twice, and stopped before it is freed; the loop
# must still close cleanly afterwards.
add_executable(teardown_orders
    acceptance/teardown_orders.c
)

target_link_libraries(teardown_orders
    uvrpc
    pthread
    m
    rt
)

target_include_directories(teardown_orders
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME teardown_orders COMMAND teardown_orders)
set_tests_properties(teardown_orders PROPERTIES
    LABELS "acceptance"
    TIMEOUT 180
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME teardown_orders_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:teardown_orders>
    )
    set_tests_properties(teardown_orders_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 600)
endif()

# The TCP transport refuses a connection past UVBUS_MAX_CLIENTS by returning
# from its connection callback without accepting it -- which leaves the peer
# connected to nothing. Heavy: filling the table means UVBUS_MAX_CLIENTS (1024)
# live accepted connections, ~256 MB of server-side client blocks, so it carries
# its own label and the sanitizer rounds leave it out.
add_executable(tcp_capacity
    acceptance/tcp_capacity.c
)

target_link_libraries(tcp_capacity
    uvrpc
    pthread
    m
    rt
)

target_include_directories(tcp_capacity
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME tcp_capacity COMMAND tcp_capacity)
set_tests_properties(tcp_capacity PROPERTIES
    LABELS "acceptance;heavy"
    TIMEOUT 300
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME tcp_capacity_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:tcp_capacity>
    )
    set_tests_properties(tcp_capacity_memcheck PROPERTIES
        LABELS "memcheck;heavy"
        TIMEOUT 900)
endif()

# The stream transports read the client's own connection through on_client_read,
# and its EOF branch was gated to the server side -- so the report inside
# tcp_forget_client()/ipc_forget_client() never reached a client either, and
# uvrpc_client kept is_connected set after its server was gone. TCP and IPC: the
# two that own a socket to close.
add_executable(client_sees_close
    acceptance/client_sees_close.c
)

target_link_libraries(client_sees_close
    uvrpc
    pthread
    m
    rt
)

target_include_directories(client_sees_close
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)

add_test(NAME client_sees_close COMMAND client_sees_close)
set_tests_properties(client_sees_close PROPERTIES
    LABELS "acceptance"
    TIMEOUT 120
)

if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME client_sees_close_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:client_sees_close>
    )
    set_tests_properties(client_sees_close_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# Registry contract: INPROC and SAMELOOP share a registry the caller creates and
# hands to every config that has to see the others. It is an internal header, so
# the test includes it directly.
add_executable(loop_registry_test
    loop_registry_test.c
)

target_link_libraries(loop_registry_test
    uvrpc
    pthread
    m
    rt
)

target_include_directories(loop_registry_test
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../generated
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/uthash/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/flatcc/include
)

add_test(NAME loop_registry COMMAND loop_registry_test)
set_tests_properties(loop_registry PROPERTIES TIMEOUT 60)

# DSL generator round trip. Drives the generated client function over a live
# connection and asserts on what the server decoded -- a test that re-implemented
# the encoder in C would pass against a generator that emits broken code.
# The generated sources come from the build-wide generate_dsl target, so this
# test and the log_service demos exercise the same output.
if(UVRPC_DSL_AVAILABLE)
    # The GENERATED property is directory-scoped, so it has to be set here too:
    # add_executable resolves sources at generate time and these do not exist
    # until generate_dsl runs.
    # Only log_service: the test asserts on that generator's output. Linking
    # the rpc_api bindings as well would demand three service handlers it does
    # not implement, because every server stub references its own.
    set_source_files_properties(${LOG_SERVICE_SOURCES} PROPERTIES GENERATED TRUE)
    add_executable(dsl_codegen_test
        dsl_codegen_test.c
        ${LOG_SERVICE_SOURCES}
    )

    add_dependencies(dsl_codegen_test generate_dsl)

    target_link_libraries(dsl_codegen_test
        uvrpc
        pthread
        m
        rt
    )

    target_include_directories(dsl_codegen_test
        PRIVATE
        ${UVRPC_DSL_GEN_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../generated
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/flatcc/include
    )

    add_test(NAME dsl_codegen COMMAND dsl_codegen_test)
    set_tests_properties(dsl_codegen PROPERTIES TIMEOUT 120)

    # The same generated bindings the examples use, exercised over SAMELOOP so
    # the test needs no port and no second process. Covers what the sync
    # wrapper and the stub's error path get wrong silently otherwise.
    set_source_files_properties(${KV_SOURCES} PROPERTIES GENERATED TRUE)
    add_executable(generated_api_test
        generated_api_test.c
        ${KV_SOURCES}
    )
    add_dependencies(generated_api_test generate_dsl)
    target_link_libraries(generated_api_test
        uvrpc
        pthread
        m
        rt
    )
    target_include_directories(generated_api_test
        PRIVATE
        ${UVRPC_KV_GEN_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../generated
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/flatcc/include
    )
    add_test(NAME generated_api COMMAND generated_api_test)
    set_tests_properties(generated_api PROPERTIES TIMEOUT 120)

    # [string] fields: the one array shape whose elements are individually
    # owned copies. Same SAMELOOP harness, separate schema because kv.fbs has
    # no string vector to exercise.
    set_source_files_properties(${STRINGS_SOURCES} PROPERTIES GENERATED TRUE)
    add_executable(generated_strings_test
        generated_strings_test.c
        ${STRINGS_SOURCES}
    )
    add_dependencies(generated_strings_test generate_dsl)
    target_link_libraries(generated_strings_test
        uvrpc
        pthread
        m
        rt
    )
    target_include_directories(generated_strings_test
        PRIVATE
        ${UVRPC_STRINGS_GEN_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../generated
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/flatcc/include
    )
    add_test(NAME generated_strings COMMAND generated_strings_test)
    set_tests_properties(generated_strings PROPERTIES TIMEOUT 120)

    # [Table] fields, in both directions. This path used to be emitted without
    # ever being compiled; the schema exists so a change to it fails the build
    # or this test rather than a user's project.
    set_source_files_properties(${TABLE_ARRAYS_SOURCES} PROPERTIES GENERATED TRUE)
    add_executable(generated_table_array_test
        generated_table_array_test.c
        ${TABLE_ARRAYS_SOURCES}
    )
    add_dependencies(generated_table_array_test generate_dsl)
    target_link_libraries(generated_table_array_test
        uvrpc
        pthread
        m
        rt
    )
    target_include_directories(generated_table_array_test
        PRIVATE
        ${UVRPC_TABLE_ARRAYS_GEN_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../generated
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/flatcc/include
    )
    add_test(NAME generated_table_array COMMAND generated_table_array_test)
    set_tests_properties(generated_table_array PROPERTIES TIMEOUT 120)

    # Every vector shape in one table: primitive vectors wider than a byte, a
    # bool vector, string and table vectors, all copied by _sync/_all/_any.
    set_source_files_properties(${SHAPES_SOURCES} PROPERTIES GENERATED TRUE)
    add_executable(generated_shapes_test
        generated_shapes_test.c
        ${SHAPES_SOURCES}
    )
    add_dependencies(generated_shapes_test generate_dsl)
    target_link_libraries(generated_shapes_test
        uvrpc
        pthread
        m
        rt
    )
    target_include_directories(generated_shapes_test
        PRIVATE
        ${UVRPC_SHAPES_GEN_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../generated
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/flatcc/include
    )
    add_test(NAME generated_shapes COMMAND generated_shapes_test)
    set_tests_properties(generated_shapes PROPERTIES TIMEOUT 120)
else()
    message(STATUS "Skipping dsl_codegen test: python3 with jinja2 not available")
endif()

# Negative tests from the 2026-11-27 full code review. The memory-safety cases
# are silent under the default mimalloc build; the CI ASan job builds this file
# with the system allocator and -fsanitize=address, which is where a regression
# on those cases fails.
add_executable(review_wire_regressions
    acceptance/review_wire_regressions.c
)
target_link_libraries(review_wire_regressions
    uvrpc
    pthread
    m
    rt
)
target_include_directories(review_wire_regressions
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)
add_test(NAME review_wire_regressions COMMAND review_wire_regressions)
set_tests_properties(review_wire_regressions PROPERTIES
    LABELS "acceptance"
    TIMEOUT 90)

add_executable(review_async_regressions
    acceptance/review_async_regressions.c
)
target_link_libraries(review_async_regressions
    uvrpc
    pthread
    m
    rt
)
target_include_directories(review_async_regressions
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/uthash/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)
add_test(NAME review_async_regressions COMMAND review_async_regressions)
set_tests_properties(review_async_regressions PROPERTIES
    LABELS "acceptance"
    TIMEOUT 120)

# Allocation-failure paths cannot be reached from a normal run. Link-time
# wrapping lets one chosen allocation fail per case, so the old behaviour
# (encoder reporting success, hashing a NULL name, leaked submit accounting)
# is observable instead of latent.
add_executable(review_oom_regressions
    acceptance/review_oom_regressions.c
)
target_link_libraries(review_oom_regressions
    uvrpc
    pthread
    m
    rt
)
target_include_directories(review_oom_regressions
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/flatcc/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)
target_link_options(review_oom_regressions PRIVATE
    -Wl,--wrap=uvrpc_alloc
    -Wl,--wrap=uvrpc_realloc
    -Wl,--wrap=uvrpc_strdup
    -Wl,--wrap=flatcc_builder_finalize_buffer
    -Wl,--wrap=uvrpc_msgid_ctx_new
    -Wl,--wrap=uvbus_config_new
    -Wl,--wrap=uv_timer_init
)
add_test(NAME review_oom_regressions COMMAND review_oom_regressions)
set_tests_properties(review_oom_regressions PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60)

# One of the OOM paths (bus config allocation) leaks rather than misbehaves,
# and a leak is invisible without a checker: the plain entry passes whether
# the ring is freed or not.
if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
    add_test(NAME review_oom_regressions_memcheck
        COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
            --quiet
            --error-exitcode=9
            --leak-check=full
            --show-leak-kinds=definite
            --errors-for-leak-kinds=definite
            $<TARGET_FILE:review_oom_regressions>
    )
    set_tests_properties(review_oom_regressions_memcheck PROPERTIES
        LABELS "memcheck"
        TIMEOUT 300)
endif()

# The socket drivers' synchronous uv_write failure branches have no natural
# trigger. Wrap uv_write so one chosen call fails, then assert the mapped error
# code (client) and the freed frame/request (server, via ASan).
add_executable(review_write_failure
    acceptance/review_write_failure.c
)
target_link_libraries(review_write_failure
    uvrpc
    pthread
    m
    rt
)
target_include_directories(review_write_failure
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)
target_link_options(review_write_failure PRIVATE
    -Wl,--wrap=uv_write
    -Wl,--wrap=uv_udp_send
)
add_test(NAME review_write_failure COMMAND review_write_failure)
set_tests_properties(review_write_failure PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60)

# The "accepted client cannot start reading" branch, failed on purpose. It was
# the one sibling divergence found by reading source rather than by a red test
# (6160c5c), so it gets one now.
add_executable(review_read_start_failure
    acceptance/review_read_start_failure.c
)
target_link_libraries(review_read_start_failure
    uvrpc
    pthread
    m
    rt
)
target_include_directories(review_read_start_failure
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/flatcc/include
)
target_link_options(review_read_start_failure PRIVATE
    -Wl,--wrap=uv_read_start
    -Wl,--wrap=uv_udp_recv_start
)
add_test(NAME review_read_start_failure COMMAND review_read_start_failure)
set_tests_properties(review_read_start_failure PROPERTIES
    LABELS "acceptance"
    TIMEOUT 60)

# Example smoke gate. The demos own their loops; the ones that used
# UV_RUN_DEFAULT while a client was connected hung forever instead of failing,
# and plain compilation never caught that. The script runs each demo with a
# hard timeout and checks an observable marker, so both hangs and missing
# results fail the test.
find_program(UVRPC_BASH_EXECUTABLE bash)
# Only when the examples are part of this build: the smoke scripts check
# dist/bin for the demo executables, so with examples off they failed wholesale
# -- or, worse, passed against binaries another build configuration had left
# in the shared dist/bin.
if(UVRPC_BASH_EXECUTABLE AND UVRPC_BUILD_EXAMPLES)
    add_test(NAME examples_smoke
        COMMAND ${UVRPC_BASH_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/examples/smoke_test.sh
    )
    # The demos use hard-coded ports (15555, 8888, 7777, 5555 ...). Under
    # `ctest -j` a parallel test binding the same port makes listen() fail with
    # -6, which surfaced once as `uvbus_simple_test: Failed to listen` while
    # uvbus_unit_tests was using 15555. RUN_SERIAL makes ctest wait until no
    # other test is running instead of trying to give each demo a port: there
    # are dozens of them, and most take the address as a literal in main().
    set_tests_properties(examples_smoke PROPERTIES
        LABELS "acceptance"
        TIMEOUT 300
        RUN_SERIAL TRUE)

    add_test(NAME examples_paired_smoke
        COMMAND ${UVRPC_BASH_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/examples/paired_smoke_test.sh
    )
    set_tests_properties(examples_paired_smoke PROPERTIES
        LABELS "acceptance"
        TIMEOUT 300
        RUN_SERIAL TRUE)
endif()

# Scale-out unit: independent instances on separate loops in separate threads.
# The library creates no threads; this checks the instances really are
# independent (no shared mutable state). TSan-friendly: link pthread is enough.
add_executable(multiloop_threads
    acceptance/multiloop_threads.c
)
target_link_libraries(multiloop_threads
    uvrpc
    pthread
    m
    rt
)
target_include_directories(multiloop_threads
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)
add_test(NAME multiloop_threads COMMAND multiloop_threads)
set_tests_properties(multiloop_threads PROPERTIES
    LABELS "acceptance"
    TIMEOUT 120)

# UDP with many peers: the server's per-peer address table must route every
# echo back to the peer that sent it. Stop-and-wait with bounded resends keeps
# the assertion exact even if loopback drops a datagram.
add_executable(udp_many_peers
    acceptance/udp_many_peers.c
)
target_link_libraries(udp_many_peers
    uvrpc
    pthread
    m
    rt
)
target_include_directories(udp_many_peers
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
)
add_test(NAME udp_many_peers COMMAND udp_many_peers)
set_tests_properties(udp_many_peers PROPERTIES
    LABELS "acceptance"
    TIMEOUT 120)

# TLS over TCP, only when the feature is compiled in.
if(UVRPC_ENABLE_TLS)
    add_executable(tls_roundtrip
        acceptance/tls_roundtrip.c
    )
    target_link_libraries(tls_roundtrip
        uvrpc
        pthread
        m
        rt
    )
    target_include_directories(tls_roundtrip
        PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps/libuv/include
    )
    add_test(NAME tls_roundtrip COMMAND tls_roundtrip)
    set_tests_properties(tls_roundtrip PROPERTIES
        LABELS "acceptance"
        TIMEOUT 120)

    # Second leak signal beside the ASan job: valgrind works on the plain TLS
    # build (it cannot run an ASan binary).
    if(UVRPC_VALGRIND_EXECUTABLE AND NOT UVRPC_SANITIZING)
        add_test(NAME tls_roundtrip_memcheck
            COMMAND ${UVRPC_VALGRIND_EXECUTABLE}
                --quiet
                --error-exitcode=9
                --leak-check=full
                --show-leak-kinds=definite
                --errors-for-leak-kinds=definite
                $<TARGET_FILE:tls_roundtrip>
        )
        set_tests_properties(tls_roundtrip_memcheck PROPERTIES
            LABELS "memcheck"
            TIMEOUT 300)
    endif()
endif()

# Integration tests
add_subdirectory(integration)


# The merged archive is a release asset that no target links: users consume it
# as -l:libuvrpc_full.a. Link a program through it with nothing else on the
# line, so a dropped member fails here instead of in a CI shell step.
# Only the static configuration produces a meaningful merged archive.
if(TARGET uvrpc_merged AND UVRPC_STATIC_LINKING)
    add_executable(full_archive_smoke full_archive_smoke.c)
    add_dependencies(full_archive_smoke uvrpc_merged)
    target_include_directories(full_archive_smoke
        PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
    )
    target_link_libraries(full_archive_smoke
        ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/libuvrpc_full.a
        pthread
        m
        rt
        dl
    )
    add_test(NAME full_archive_smoke COMMAND full_archive_smoke)
    set_tests_properties(full_archive_smoke PROPERTIES
        LABELS "acceptance"
        TIMEOUT 60)
endif()

# The API reference examples must compile and run: a page showing code that no
# longer builds is worse than no page at all.
find_program(UVRPC_DOCS_BASH bash)
# The examples link the merged archive: it is instrumented in sanitizer builds
# (no matching runtime for a plain cc link) and only meaningful in the static
# configuration, where it exists.
if(UVRPC_DOCS_BASH AND NOT UVRPC_SANITIZING AND UVRPC_STATIC_LINKING)
    add_test(NAME docs_examples
        COMMAND ${UVRPC_DOCS_BASH} ${CMAKE_SOURCE_DIR}/scripts/check_docs_examples.sh)
    set_tests_properties(docs_examples PROPERTIES
        LABELS "acceptance"
        TIMEOUT 300)
endif()

# examples/README.md must only reference binaries that exist: a README that
# sends a newcomer to a missing executable is worse than none.
find_program(UVRPC_README_BASH bash)
if(UVRPC_README_BASH AND UVRPC_BUILD_EXAMPLES)
    add_test(NAME examples_readme
        COMMAND ${UVRPC_README_BASH} ${CMAKE_SOURCE_DIR}/scripts/check_examples_readme.sh)
    set_tests_properties(examples_readme PROPERTIES
        LABELS "acceptance"
        TIMEOUT 60)
endif()
