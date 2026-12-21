cmake_minimum_required(VERSION 3.15)
project(uvrpc VERSION 0.1.4 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
# gtest needs C++17 (string_view, *_v traits). gcc defaults to gnu++17, clang 14
# to gnu++14, so leaving it unset made the build depend on the compiler.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Default to Release if not specified
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

# Release mode flags
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-O2 -DNDEBUG)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -s")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -s")
endif()

# Output directories
set(CMAKE_BINARY_DIR ${CMAKE_SOURCE_DIR}/build)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/dist/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/dist/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/dist/lib)

# Multi-config generators (like Visual Studio)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_RUNTIME_OUTPUT_DIRECTORY})
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_RUNTIME_OUTPUT_DIRECTORY})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_DEBUG ${CMAKE_LIBRARY_OUTPUT_DIRECTORY})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_RELEASE ${CMAKE_LIBRARY_OUTPUT_DIRECTORY})
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_DEBUG ${CMAKE_ARCHIVE_OUTPUT_DIRECTORY})
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_RELEASE ${CMAKE_ARCHIVE_OUTPUT_DIRECTORY})

# Options
option(UVRPC_STATIC_LINKING "Use static linking" ON)
option(UVRPC_BUILD_TESTS "Build tests" OFF)
option(UVRPC_BUILD_EXAMPLES "Build examples" ON)
# TLS is optional: OFF keeps the default build free of the mbedTLS dependency.
# ON compiles it into the TCP transport and requires deps/mbedtls (setup_deps.sh).
option(UVRPC_ENABLE_TLS "TLS for the TCP transport (requires mbedTLS)" OFF)
# Warnings in the library are errors. ON by default: a gate that has to be
# remembered is the grep-the-compiler-output gate this replaced, which CI ran
# on an always-empty log. Scope is the two library targets, where -Wall -Wextra
# -Wpedantic already live -- tests and examples are not gated.
option(UVRPC_WERROR "Treat compiler warnings as errors in the library" ON)

# Memory allocator option (default: mimalloc)
set(UVRPC_ALLOCATOR_DEFAULT "mimalloc" CACHE STRING "Memory allocator: system or mimalloc")
set_property(CACHE UVRPC_ALLOCATOR_DEFAULT PROPERTY STRINGS "system" "mimalloc")

# Add Mimalloc include if using mimalloc
if(UVRPC_ALLOCATOR_DEFAULT STREQUAL "mimalloc")
    include_directories(${CMAKE_CURRENT_SOURCE_DIR}/deps/mimalloc/include)
    add_definitions(-DUVRPC_DEFAULT_ALLOCATOR=1)
elseif(UVRPC_ALLOCATOR_DEFAULT STREQUAL "system")
    add_definitions(-DUVRPC_DEFAULT_ALLOCATOR=0)
else()
    message(FATAL_ERROR "Invalid allocator type: ${UVRPC_ALLOCATOR_DEFAULT}. Must be 'system' or 'mimalloc'")
endif()

message(STATUS "UVRPC Allocator: ${UVRPC_ALLOCATOR_DEFAULT}")

# Debug logging options
option(UVRPC_DEBUG_LOGGING "Enable debug logging (adds UVRPC_DEBUG and UVBUS_DEBUG macros)" OFF)

if(UVRPC_DEBUG_LOGGING)
    add_definitions(-DUVRPC_DEBUG)
    add_definitions(-DUVBUS_DEBUG)
    message(STATUS "Debug logging: ENABLED")
else()
    message(STATUS "Debug logging: DISABLED")
endif()

# Find required packages
find_package(Threads REQUIRED)

# Enable CTest at the top level so `ctest` run from build/ discovers tests.
# (tests/CMakeLists.txt also calls enable_testing(); this makes it work from
# the build root regardless, and lets us attach a default timeout below.)
enable_testing()
include(CTest)

# Include dependency management
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Dependencies.cmake)

# Include directories
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${UTHASH_INCLUDE_DIR}
    ${FLATCC_INCLUDE_DIR}
    ${LIBUV_INCLUDE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/generated
)

# Source files
set(UVRPC_SOURCES
    src/uvrpc_context.c
    src/uvrpc_flatbuffers.c
    src/uvrpc_server.c
    src/uvrpc_client.c
    src/uvrpc_msgid.c
    src/uvrpc_allocator.c
    src/uvrpc_async.c
    src/uvrpc_primitives.c
    src/uvrpc_config.c
    src/uvrpc_strerror.c
    src/uvasync.c
    src/uvbus.c
    src/uvbus_transport_tcp.c
    src/uvbus_tls.c
    src/uvbus_transport_udp.c
    src/uvbus_transport_ipc.c
    src/uvbus_transport_inproc.c
    src/uvbus_transport_sameloop.c
    src/uvbus_loop_registry.c
)

# Headers
set(UVRPC_HEADERS
    include/uvrpc.h
    include/uvrpc_allocator.h
    include/uvrpc_context.h
    include/uvrpc_flatbuffers.h
    include/uvrpc_msgid.h
    include/uvrpc_primitives.h
    include/uvrpc_strerror.h
    include/uvrpc_async.h
    include/uvbus.h
    include/uvbus_config.h
    src/uvrpc_flatbuffers.h
)

# Static library
add_library(uvrpc STATIC ${UVRPC_SOURCES})
# -Werror, with one exclusion: generated/flatbuffers_common_builder.h trips
# -Wmisleading-indentation in 192 places of flatcc's own macro spelling. That
# header is rewritten by the flatcc command below, so it cannot be fixed in
# place; the class stays a warning and everything else is fatal.
target_compile_options(uvrpc PRIVATE -Wall -Wextra -Wpedantic
    $<$<BOOL:${UVRPC_WERROR}>:-Werror -Wno-error=misleading-indentation>)
target_link_libraries(uvrpc PUBLIC Threads::Threads m rt)
target_include_directories(uvrpc PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${GENERATED_DIR}
)

# Shared library with all dependencies linked
add_library(uvrpc_shared SHARED ${UVRPC_SOURCES})
target_compile_options(uvrpc_shared PRIVATE -Wall -Wextra -Wpedantic
    $<$<BOOL:${UVRPC_WERROR}>:-Werror -Wno-error=misleading-indentation>)
set_target_properties(uvrpc_shared PROPERTIES OUTPUT_NAME "uvrpc" VERSION ${PROJECT_VERSION} SOVERSION 0)
target_link_libraries(uvrpc_shared PUBLIC Threads::Threads m rt dl)
target_include_directories(uvrpc_shared PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${GENERATED_DIR}
)

# Add dependencies for static library
if(UVRPC_ALLOCATOR_DEFAULT STREQUAL "mimalloc")
    target_link_libraries(uvrpc PUBLIC ${MIMALLOC_LIBRARIES})
    target_include_directories(uvrpc PUBLIC ${MIMALLOC_INCLUDE_DIR})
endif()

target_link_libraries(uvrpc PUBLIC ${LIBUV_LIBRARIES})
target_include_directories(uvrpc PUBLIC ${LIBUV_INCLUDE_DIR})

target_link_libraries(uvrpc PUBLIC ${FLATCC_LIBRARIES} ${FLATCC_RT_LIBRARY})
target_include_directories(uvrpc PUBLIC ${FLATCC_INCLUDE_DIR})

if(UVRPC_ENABLE_TLS)
    target_link_libraries(uvrpc PUBLIC ${MBEDTLS_LIBRARIES})
    target_include_directories(uvrpc PUBLIC ${MBEDTLS_INCLUDE_DIR})
    target_compile_definitions(uvrpc PUBLIC UVRPC_ENABLE_TLS=1)
endif()

# Add dependencies for shared library (same as static)
if(UVRPC_ALLOCATOR_DEFAULT STREQUAL "mimalloc")
    target_link_libraries(uvrpc_shared PUBLIC ${MIMALLOC_LIBRARIES})
    target_include_directories(uvrpc_shared PUBLIC ${MIMALLOC_INCLUDE_DIR})
endif()

target_link_libraries(uvrpc_shared PUBLIC ${LIBUV_LIBRARIES})
target_include_directories(uvrpc_shared PUBLIC ${LIBUV_INCLUDE_DIR})

target_link_libraries(uvrpc_shared PUBLIC ${FLATCC_LIBRARIES} ${FLATCC_RT_LIBRARY})
target_include_directories(uvrpc_shared PUBLIC ${FLATCC_INCLUDE_DIR})

if(UVRPC_ENABLE_TLS)
    target_link_libraries(uvrpc_shared PUBLIC ${MBEDTLS_LIBRARIES})
    target_include_directories(uvrpc_shared PUBLIC ${MBEDTLS_INCLUDE_DIR})
    target_compile_definitions(uvrpc_shared PUBLIC UVRPC_ENABLE_TLS=1)
endif()

# FlatBuffers schema
set(SCHEMA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/schema)
set(RPC_SCHEMA ${SCHEMA_DIR}/rpc.fbs)
set(BENCHMARK_SERVER_SCHEMA ${SCHEMA_DIR}/benchmark_server.fbs)
set(BENCHMARK_SCHEMA ${SCHEMA_DIR}/benchmark.fbs)
set(RPC_EXAMPLE_SCHEMA ${SCHEMA_DIR}/rpc_example.fbs)
set(GENERATED_DIR ${CMAKE_CURRENT_SOURCE_DIR}/generated)

# Find flatcc compiler
find_program(FLATCC_COMPILER flatcc
    PATHS
    ${FLATCC_INSTALL_DIR}/bin
    ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/bin
)

if(NOT FLATCC_COMPILER)
    message(FATAL_ERROR "FlatCC compiler not found. Please build flatcc first.")
endif()

# Custom command to generate RPC FlatCC code
add_custom_command(
    OUTPUT ${GENERATED_DIR}/rpc_reader.h ${GENERATED_DIR}/rpc_builder.h
            ${GENERATED_DIR}/rpc_verifier.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GENERATED_DIR}
    COMMAND ${FLATCC_COMPILER} -c -v -w -o ${GENERATED_DIR} ${RPC_SCHEMA}
    DEPENDS ${RPC_SCHEMA}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Generating FlatCC code from RPC schema"
)

# Generate FlatCC code from benchmark-server schema
add_custom_command(
    OUTPUT ${GENERATED_DIR}/benchmark_server_reader.h ${GENERATED_DIR}/benchmark_server_builder.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GENERATED_DIR}
    COMMAND ${FLATCC_COMPILER} -c -w -o ${GENERATED_DIR} ${BENCHMARK_SERVER_SCHEMA}
    DEPENDS ${BENCHMARK_SERVER_SCHEMA}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Generating FlatCC code from benchmark-server schema"
)

# Generate FlatCC code from benchmark schema
add_custom_command(
    OUTPUT ${GENERATED_DIR}/benchmark_reader.h ${GENERATED_DIR}/benchmark_builder.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GENERATED_DIR}
    COMMAND ${FLATCC_COMPILER} -c -w -o ${GENERATED_DIR} ${BENCHMARK_SCHEMA}
    DEPENDS ${BENCHMARK_SCHEMA}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Generating FlatCC code from benchmark schema"
)

# Generate FlatCC code from the example schema. flatbuffers_demo needs this and
# nothing else produced it, so the demo was unbuildable.
add_custom_command(
    OUTPUT ${GENERATED_DIR}/rpc_example_reader.h ${GENERATED_DIR}/rpc_example_builder.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GENERATED_DIR}
    COMMAND ${FLATCC_COMPILER} -c -w -o ${GENERATED_DIR} ${RPC_EXAMPLE_SCHEMA}
    DEPENDS ${RPC_EXAMPLE_SCHEMA}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Generating FlatCC code from rpc-example schema"
)

add_custom_target(generate_flatcc DEPENDS ${GENERATED_DIR}/rpc_reader.h ${GENERATED_DIR}/rpc_builder.h ${GENERATED_DIR}/rpc_verifier.h ${GENERATED_DIR}/benchmark_server_reader.h ${GENERATED_DIR}/benchmark_server_builder.h ${GENERATED_DIR}/benchmark_reader.h ${GENERATED_DIR}/benchmark_builder.h ${GENERATED_DIR}/rpc_example_reader.h ${GENERATED_DIR}/rpc_example_builder.h)
add_dependencies(uvrpc generate_flatcc)
add_dependencies(uvrpc_shared generate_flatcc)

# RPC DSL codegen (Python + Jinja2). Not part of the library -- uvrpc builds
# without it -- but the DSL test and the log_service demos do, so they are
# wired to a shared generated directory here. When no interpreter can import
# jinja2 the target is simply not created and the dependents are skipped.
# The build tree, not ${GENERATED_DIR} (the source tree): these files are
# build products and must not show up as untracked files in the checkout.
set(UVRPC_DSL_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/log_service)
set(UVRPC_DSL_AVAILABLE FALSE)
find_package(Python3 COMPONENTS Interpreter QUIET)
# find_package resolves to whatever Python3_EXECUTABLE finds first, which on a
# developer machine is often a user-local interpreter without jinja2 while the
# system one has it. Probe the candidates and take the first that can import it.
set(_dsl_candidates ${Python3_EXECUTABLE} /usr/bin/python3 python3)
foreach(_candidate IN LISTS _dsl_candidates)
    if(_candidate AND NOT UVRPC_DSL_AVAILABLE)
        execute_process(
            COMMAND ${_candidate} -c "import jinja2"
            RESULT_VARIABLE _dsl_rc
            OUTPUT_QUIET ERROR_QUIET
        )
        if(_dsl_rc EQUAL 0)
            set(UVRPC_DSL_AVAILABLE TRUE)
            set(UVRPC_DSL_PYTHON ${_candidate})
        endif()
    endif()
endforeach()

if(UVRPC_DSL_AVAILABLE)
    file(GLOB _dsl_templates ${CMAKE_CURRENT_SOURCE_DIR}/tools/templates/*.j2)

    # Generate the RPC DSL bindings for one schema. ARGN lists the service
    # prefixes the generator emits for it; each yields four files. The output
    # list has to be spelled out because add_executable resolves its sources at
    # generate time, and an output CMake does not know about is one it will not
    # wait for.
    function(uvrpc_dsl_generate prefix schema outdir)
        set(_outputs "")
        set(_sources "")
        foreach(_svc IN LISTS ARGN)
            foreach(_ext _client.c _rpc_common.c _server_stub.c _api.h)
                list(APPEND _outputs ${outdir}/${_svc}${_ext})
            endforeach()
            list(APPEND _sources ${outdir}/${_svc}_client.c)
            list(APPEND _sources ${outdir}/${_svc}_rpc_common.c)
            list(APPEND _sources ${outdir}/${_svc}_server_stub.c)
        endforeach()
        get_filename_component(_schema_name ${schema} NAME_WE)
        add_custom_command(
            OUTPUT ${_outputs}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${outdir}
            COMMAND ${UVRPC_DSL_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/uvrpcc.py
                    --flatcc ${FLATCC_COMPILER}
                    ${schema}
                    -o ${outdir}
            # The templates decide what the generated code does, so editing one
            # must rerun the generator rather than leave dependents on stale
            # output.
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/uvrpcc.py
                    ${schema}
                    ${_dsl_templates}
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            COMMENT "Generating RPC DSL code from ${_schema_name}.fbs"
            VERBATIM
        )
        set_source_files_properties(${_sources} PROPERTIES GENERATED TRUE)
        # A server stub references that service's handler, so linking one
        # pulls in a symbol the program has to supply. A client-only demo wants
        # the wrappers without that obligation, so both lists are exported.
        set(_clients "")
        foreach(_svc IN LISTS ARGN)
            list(APPEND _clients ${outdir}/${_svc}_client.c)
        endforeach()
        # Named outputs, not ones keyed off the directory: a variable name
        # cannot contain the slashes in the path.
        set(${prefix}_SOURCES "${_sources}" PARENT_SCOPE)
        set(${prefix}_CLIENT_SOURCES "${_clients}" PARENT_SCOPE)
        set(${prefix}_APIS "" PARENT_SCOPE)
        foreach(_svc IN LISTS ARGN)
            list(APPEND _apis ${outdir}/${_svc}_api.h)
        endforeach()
        set(${prefix}_APIS "${_apis}" PARENT_SCOPE)
    endfunction()

    set(UVRPC_DSL_API_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/rpc_api)
    uvrpc_dsl_generate(LOG_SERVICE ${SCHEMA_DIR}/log_service.fbs ${UVRPC_DSL_GEN_DIR}
                       log_logservice)
    uvrpc_dsl_generate(RPC_API ${SCHEMA_DIR}/rpc_api.fbs ${UVRPC_DSL_API_GEN_DIR}
                       rpc_mathservice rpc_userservice rpc_echoservice)
    set(UVRPC_DSL_BENCH_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/benchmark)
    uvrpc_dsl_generate(BENCH ${SCHEMA_DIR}/benchmark.fbs ${UVRPC_DSL_BENCH_GEN_DIR}
                       benchmark_benchmarkservice)
    set(UVRPC_KV_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/kv)
    uvrpc_dsl_generate(KV ${SCHEMA_DIR}/kv.fbs ${UVRPC_KV_GEN_DIR}
                       kv_kvservice)

    # Two services in one schema, deployed as two processes: the example builds
    # one server per service and one client that talks to both.
    set(UVRPC_SHOP_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/shop)
    uvrpc_dsl_generate(SHOP ${SCHEMA_DIR}/shop.fbs ${UVRPC_SHOP_GEN_DIR}
                       shop_inventoryservice shop_shopauditservice)

    # A schema whose only purpose is the one field shape kv.fbs does not use:
    # vectors of strings, in both directions. Built by generated_strings_test.
    set(UVRPC_STRINGS_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/strings)
    uvrpc_dsl_generate(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/tests/schema/strings.fbs
                       ${UVRPC_STRINGS_GEN_DIR} strings_stringservice)

    # Vector-of-tables in both directions, the shape kv.fbs and strings.fbs
    # both lack. Built by generated_table_array_test.
    set(UVRPC_TABLE_ARRAYS_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/table_arrays)
    uvrpc_dsl_generate(TABLE_ARRAYS
                       ${CMAKE_CURRENT_SOURCE_DIR}/tests/schema/table_arrays.fbs
                       ${UVRPC_TABLE_ARRAYS_GEN_DIR} ta_tableservice)

    # The whole vector shape matrix in one table: primitive vectors wider than
    # a byte, a bool vector, plus the string and table vectors. Built by
    # generated_shapes_test.
    set(UVRPC_SHAPES_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/shapes)
    uvrpc_dsl_generate(SHAPES ${CMAKE_CURRENT_SOURCE_DIR}/tests/schema/shapes.fbs
                       ${UVRPC_SHAPES_GEN_DIR} sh_shapeservice)

    # add_executable resolves its sources at generate time, so sources that a
    # custom command has not produced yet have to be declared GENERATED or
    # configuration fails outright on a clean checkout.
    set(UVRPC_DSL_SOURCES ${LOG_SERVICE_SOURCES} ${RPC_API_SOURCES})
    add_custom_target(generate_dsl DEPENDS ${LOG_SERVICE_APIS} ${RPC_API_APIS} ${BENCH_APIS} ${KV_APIS} ${STRINGS_APIS} ${SHOP_APIS} ${TABLE_ARRAYS_APIS} ${SHAPES_APIS})
    message(STATUS "RPC DSL codegen: ${UVRPC_DSL_PYTHON}")
else()
    message(STATUS "RPC DSL codegen unavailable (no python3 with jinja2); DSL test and log_service demos are skipped")
endif()

# Create merged static library with all dependencies.
#
# Built with an `ar` MRI script (CREATE/ADDLIB/SAVE) instead of extracting every
# archive into one directory and repacking. The old `ar x` + `ar rcs *.o` flattening
# keyed objects by basename, so libuv's src/random.c and mimalloc's src/random.c
# collided and one was silently dropped -- users linking -l:libuvrpc_full.a got
# "undefined reference to `uv_random'".
# Snapshot the freshly linked archive so the merge reads a fixed input. It used
# to also overwrite dist/lib/libuvrpc.a with the merged result, which meant every
# target that linked uvrpc had to wait for uvrpc_merged -- ld could otherwise
# read that file while it was being rewritten and fail with "no more archived
# files". Nothing needed that: uvrpc links libuv, flatcc and mimalloc as PUBLIC
# libraries, so anything linking uvrpc already gets those symbols transitively.
# The merged archive is a separate deliverable, not a shadow of libuvrpc.a.
add_custom_command(TARGET uvrpc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:uvrpc> ${CMAKE_CURRENT_BINARY_DIR}/libuvrpc_pristine.a
    COMMENT "Snapshotting pristine libuvrpc archive"
    VERBATIM
)

set(UVRPC_MERGE_SCRIPT ${CMAKE_CURRENT_BINARY_DIR}/uvrpc_merge.mri)
file(WRITE ${UVRPC_MERGE_SCRIPT} "CREATE ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/libuvrpc_full.a\n")
file(APPEND ${UVRPC_MERGE_SCRIPT} "ADDLIB ${CMAKE_CURRENT_BINARY_DIR}/libuvrpc_pristine.a\n")
file(APPEND ${UVRPC_MERGE_SCRIPT} "ADDLIB ${LIBUV_LIBRARIES}\n")
file(APPEND ${UVRPC_MERGE_SCRIPT} "ADDLIB ${FLATCC_LIBRARIES}\n")
file(APPEND ${UVRPC_MERGE_SCRIPT} "ADDLIB ${FLATCC_RT_LIBRARY}\n")
if(UVRPC_ENABLE_TLS)
    foreach(_mbedlib ${MBEDTLS_LIBRARIES})
        file(APPEND ${UVRPC_MERGE_SCRIPT} "ADDLIB ${_mbedlib}\n")
    endforeach()
endif()
if(UVRPC_ALLOCATOR_DEFAULT STREQUAL "mimalloc")
    file(APPEND ${UVRPC_MERGE_SCRIPT} "ADDLIB ${MIMALLOC_LIBRARIES}\n")
endif()
file(APPEND ${UVRPC_MERGE_SCRIPT} "SAVE\nEND\n")

add_custom_target(uvrpc_merged ALL
    DEPENDS uvrpc ${UVRPC_MERGE_SCRIPT}
    COMMAND bash -c "${CMAKE_AR} -M < ${UVRPC_MERGE_SCRIPT}"
    COMMAND ${CMAKE_RANLIB} ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/libuvrpc_full.a
    COMMENT "Creating merged static library with all dependencies"
    VERBATIM
)

# Examples
if(UVRPC_BUILD_EXAMPLES)

# Build benchmark
add_subdirectory(benchmark)

    # -static and -fsanitize are mutually exclusive: the driver refuses the
    # link ("cannot specify -static with -fsanitize=address"), so an ASan or
    # UBSan build of the examples could never be produced. Detect the sanitizer
    # and drop the static link rather than making whoever runs one remember to
    # turn the examples off.
    set(_uvrpc_sanitizing FALSE)
    if(CMAKE_C_FLAGS MATCHES "-fsanitize" OR CMAKE_EXE_LINKER_FLAGS MATCHES "-fsanitize")
        set(_uvrpc_sanitizing TRUE)
    endif()

    function(create_example_target name)
        add_executable(${name} examples/${name}.c)

        # Always use static linking for example programs
        target_link_libraries(${name}
            uvrpc
            Threads::Threads
            m
            rt
            dl
        )

        if(NOT _uvrpc_sanitizing)
            set_target_properties(${name} PROPERTIES LINK_FLAGS "-static -pthread")
        endif()

        add_dependencies(${name} generate_flatcc)
    endfunction()

    # Create example targets
    
    # Basic RPC examples
    create_example_target(simple_server)
    create_example_target(simple_client)
    # Service composition: a frontend handler that calls a backend over RPC.
    create_example_target(minimal_gateway)
    create_example_target(simple_inproc)
    create_example_target(udp_rpc_demo)
    create_example_target(sameloop_rpc_demo)
    
    # Oneway RPC examples
    create_example_target(test_oneway)

    # The log_service demos are generated from the DSL rather than hand-written,
    # so they need the generated sources. They were skipped for years because
    # nothing produced them; generate_dsl now does, and building them here is
    # what keeps the generator and the library from drifting apart -- these two
    # files were the only real users of the generated API, and both had rotted
    # against it unnoticed.
    if(UVRPC_DSL_AVAILABLE)
        foreach(_demo log_simple_demo log_service_demo)
            add_executable(${_demo}
                examples/${_demo}.c
                ${LOG_SERVICE_SOURCES}
            )
            target_link_libraries(${_demo} uvrpc Threads::Threads m rt dl)
            target_include_directories(${_demo}
                PRIVATE
                ${UVRPC_DSL_GEN_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/generated
                ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv/include
                ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/include
            )
            add_dependencies(${_demo} generate_dsl)
            add_dependencies(${_demo} uvrpc_merged)
        endforeach()

        # A complete application rather than a demo of one call: schema ->
        # generated bindings -> handlers -> client. The server links the stub
        # and the combinators; the client links the generated client. They are
        # separate executables because that is how the framework is used.
        add_executable(kv_server
            examples/kv_server.c
            ${UVRPC_KV_GEN_DIR}/kv_kvservice_server_stub.c
            ${UVRPC_KV_GEN_DIR}/kv_kvservice_rpc_common.c
        )
        add_executable(kv_client
            examples/kv_client.c
            ${KV_CLIENT_SOURCES}
        )
        foreach(_kv_demo kv_server kv_client)
            target_link_libraries(${_kv_demo} uvrpc Threads::Threads m rt dl)
            target_include_directories(${_kv_demo}
                PRIVATE
                ${UVRPC_KV_GEN_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/generated
                ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv/include
                ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/include
            )
            add_dependencies(${_kv_demo} generate_dsl)
        endforeach()

        # The same schema, split across processes: one server per service, on
        # its own port, plus a client that talks to both. The servers share no
        # code -- only schema/shop.fbs.
        add_executable(shop_inventory_server
            examples/shop_inventory_server.c
            ${UVRPC_SHOP_GEN_DIR}/shop_inventoryservice_server_stub.c
            ${UVRPC_SHOP_GEN_DIR}/shop_inventoryservice_rpc_common.c
        )
        add_executable(shop_audit_server
            examples/shop_audit_server.c
            ${UVRPC_SHOP_GEN_DIR}/shop_shopauditservice_server_stub.c
            ${UVRPC_SHOP_GEN_DIR}/shop_shopauditservice_rpc_common.c
        )
        add_executable(shop_client
            examples/shop_client.c
            ${SHOP_CLIENT_SOURCES}
        )
        foreach(_shop_demo shop_inventory_server shop_audit_server shop_client)
            target_link_libraries(${_shop_demo} uvrpc Threads::Threads m rt dl)
            target_include_directories(${_shop_demo}
                PRIVATE
                ${UVRPC_SHOP_GEN_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/generated
                ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv/include
                ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/include
            )
            add_dependencies(${_shop_demo} generate_dsl)
        endforeach()
        # Same story for the demos built on schema/rpc_api.fbs: the generator
        # could already produce these bindings, but the build only ever asked it
        # for log_service.fbs, so these files had no code to compile against.
        # The retry demo: retry count lives on the client, and the benchmark
        # schema's service supplies the typed Add wrapper.
        add_executable(test_retry
            examples/test_retry.c
            ${BENCH_CLIENT_SOURCES}
            ${BENCH_SOURCES_RPC_COMMON}
        )
        target_link_libraries(test_retry uvrpc Threads::Threads m rt dl)
        target_include_directories(test_retry
            PRIVATE
            ${UVRPC_DSL_BENCH_GEN_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/generated
            ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv/include
            ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/include
        )
        add_dependencies(test_retry generate_dsl)

        add_executable(generated_client_example
            examples/generated_client_example.c
            ${BENCH_CLIENT_SOURCES}
        )
        target_link_libraries(generated_client_example uvrpc Threads::Threads m rt dl)
        target_include_directories(generated_client_example
            PRIVATE
            ${UVRPC_DSL_BENCH_GEN_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/generated
            ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv/include
            ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/include
        )
        add_dependencies(generated_client_example generate_dsl)

        # rpc_user_impl.c is deliberately not here: it is the "fill in your
        # service logic" file, an implementation fragment with no main, so it
        # has nothing to link on its own.
        # test_multi_services only creates clients, so it links no server
        # stub -- the stubs reference per-service handlers it never defines.
        add_executable(test_multi_services
            examples/test_multi_services.c
            ${RPC_API_CLIENT_SOURCES}
        )
        target_link_libraries(test_multi_services uvrpc Threads::Threads m rt dl)
        target_include_directories(test_multi_services
            PRIVATE
            ${UVRPC_DSL_API_GEN_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/generated
            ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv/include
            ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/include
        )
        add_dependencies(test_multi_services generate_dsl)

        # rpc_dsl_usage_example is about MathService alone, so it links that
        # service's bindings and implements that one handler -- linking all
        # three would demand two handlers it has no reason to define.
        add_executable(rpc_dsl_usage_example
            examples/rpc_dsl_usage_example.c
            ${UVRPC_DSL_API_GEN_DIR}/rpc_mathservice_client.c
            ${UVRPC_DSL_API_GEN_DIR}/rpc_mathservice_rpc_common.c
            ${UVRPC_DSL_API_GEN_DIR}/rpc_mathservice_server_stub.c
        )
        target_link_libraries(rpc_dsl_usage_example uvrpc Threads::Threads m rt dl)
        target_include_directories(rpc_dsl_usage_example
            PRIVATE
            ${UVRPC_DSL_API_GEN_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/generated
            ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv/include
            ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/include
        )
        add_dependencies(rpc_dsl_usage_example generate_dsl)

        # This one defines handlers for all three services in the schema.
        foreach(_demo multi_service_loop_reuse)
            add_executable(${_demo}
                examples/${_demo}.c
                ${RPC_API_SOURCES}
            )
            target_link_libraries(${_demo} uvrpc Threads::Threads m rt dl)
            target_include_directories(${_demo}
                PRIVATE
                ${UVRPC_DSL_API_GEN_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/generated
                ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv/include
                ${CMAKE_CURRENT_SOURCE_DIR}/deps/flatcc/include
            )
            add_dependencies(${_demo} generate_dsl)
        endforeach()
    else()
        message(STATUS "Skipping the DSL demos: RPC DSL codegen unavailable")
    endif()

    
    # Scenarios and the uvbus-level demos. They were written long ago and simply
    # never registered, so nothing had compiled them since; registering them is
    # what keeps them from rotting the way the unregistered ones did.
    foreach(_extra
        scenario_1_simple_request_response
        scenario_4_broadcast_mode
        flatbuffers_demo
        scenario_2_streaming_data_transfer
        scenario_3_oneway_logging
        scenario_5_mixed_mode_api
        simple_stream_dsl
        stream_dsl_demo
        stream_api_demo
        test_10_requests
        test_semaphore
        test_semaphore2
        test_simple_server
        uvbus_minimal_test
        uvbus_standalone_test
        uvbus_working_example
    )
        create_example_target(${_extra})
    endforeach()

    # Streaming RPC examples
    create_example_target(streaming_demo)

    # Advanced features
    create_example_target(async_await_demo)
    create_example_target(async_chain_demo)
    create_example_target(concurrent_demo)
    create_example_target(primitives_demo)
    create_example_target(rpc_dsl_demo)
    create_example_target(flatbuffers_simple_demo)

    # Loop lifecycle examples
    create_example_target(loop_injection_example)
    
    # UVBus examples
    create_example_target(uvbus_demo)
    create_example_target(uvbus_server_only)
    create_example_target(uvbus_client_only)
    
    # SameLoop examples
    create_example_target(test_sameloop)
    create_example_target(test_sameloop_recursion)
    create_example_target(test_sameloop_stress)
    create_example_target(test_sameloop_multiclient)
    
    # Utility and test examples
    create_example_target(debug_test)
    create_example_target(allocator_demo)
    create_example_target(msgid_demo)
    
endif()

# Print configuration summary
message(STATUS "=== UVRPC Configuration ===")
message(STATUS "Version: ${PROJECT_VERSION}")
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "Static linking: ${UVRPC_STATIC_LINKING}")
message(STATUS "Build tests: ${UVRPC_BUILD_TESTS}")
message(STATUS "Build examples: ${UVRPC_BUILD_EXAMPLES}")
message(STATUS "=============================")
# Simple test for primitives
add_executable(test_primitives_simple
    examples/test_primitives_simple.c
)
target_link_libraries(test_primitives_simple uvrpc pthread)

# Test Promise combinators
add_executable(test_promise_combinators
    examples/test_promise_combinators.c
)
target_link_libraries(test_promise_combinators uvrpc pthread)

# Test Promise basic
add_executable(test_promise_basic
    examples/test_promise_basic.c
)
target_link_libraries(test_promise_basic uvrpc pthread)

# Test Promise race debug
add_executable(test_promise_race_debug
    examples/test_promise_race_debug.c
)
target_link_libraries(test_promise_race_debug uvrpc pthread)

# Test Promise race simple
add_executable(test_promise_race_simple
    examples/test_promise_race_simple.c
)
target_link_libraries(test_promise_race_simple uvrpc pthread)

# Test Promise race only
add_executable(test_promise_race_only
    examples/test_promise_race_only.c
)
target_link_libraries(test_promise_race_only uvrpc pthread)

# uvasync demo
add_executable(uvasync_demo
    examples/uvasync_demo.c
)
target_link_libraries(uvasync_demo uvrpc pthread)

# uvasync minimal test
add_executable(uvasync_minimal_test
    examples/uvasync_minimal_test.c
)
target_link_libraries(uvasync_minimal_test uvrpc pthread)

# Tests
if(UVRPC_BUILD_TESTS)
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------- install ----
# Release packaging. Consumers need the headers plus one artifact: the merged
# archive (self-contained) or the shared library (it embeds libuv, flatcc and
# mimalloc -- ldd shows only libm and libc).
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(DIRECTORY include/
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# The public headers include <uv.h>, and the merged archive already carries
# libuv's objects: install libuv's headers too, so the package needs nothing
# but a compiler.
install(DIRECTORY ${UVRPC_DEPS_ROOT}/libuv/include/
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS uvrpc uvrpc_shared
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/libuvrpc_full.a
        DESTINATION ${CMAKE_INSTALL_LIBDIR})

configure_package_config_file(
    cmake/uvrpcConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/uvrpcConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/uvrpc)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/uvrpcConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/uvrpcConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/uvrpcConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/uvrpc)

configure_file(cmake/uvrpc.pc.in ${CMAKE_CURRENT_BINARY_DIR}/uvrpc.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/uvrpc.pc
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
