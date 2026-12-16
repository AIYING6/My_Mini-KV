cmake_minimum_required(VERSION 3.28)

project(
    minikv
    VERSION 1.0.0
    DESCRIPTION "Single-node C++20 LSM-tree storage engine"
    LANGUAGES CXX
)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "MiniKV targets Linux/POSIX (pread, pthreads). Windows users should build under WSL2.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

option(MINIKV_BUILD_EXAMPLES "Build MiniKV CLI, demos and benchmark tools" ON)
option(MINIKV_BUILD_TESTS "Build MiniKV tests" ON)
option(MINIKV_ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(MINIKV_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(MINIKV_ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(MINIKV_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(MINIKV_BUILD_FUZZERS "Build libFuzzer parser/codec targets (Clang only)" OFF)

if(MINIKV_BUILD_FUZZERS AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "MINIKV_BUILD_FUZZERS currently requires Clang/libFuzzer.")
endif()

if(MINIKV_ENABLE_ASAN AND MINIKV_ENABLE_TSAN)
    message(FATAL_ERROR "ASan and TSan cannot be enabled in the same build.")
endif()

if(MINIKV_ENABLE_ASAN)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
endif()

if(MINIKV_ENABLE_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

if(MINIKV_ENABLE_UBSAN)
    add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=undefined)
endif()

include(CTest)

# Warning set shared by the library, apps and tests.
function(project_set_warnings target)
    target_compile_options(${target} PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wshadow
        -Wnon-virtual-dtor
    )
    if(MINIKV_WARNINGS_AS_ERRORS)
        target_compile_options(${target} PRIVATE -Werror)
    endif()
endfunction()

# project_add_unit_test(<name> <source>
#                         [LIBRARIES <lib>...]
#                         [INCLUDE_DIRS <dir>...]
#                         [TIMEOUT <seconds>]
#                         [LABELS <label>...])
function(project_add_unit_test name source)
    cmake_parse_arguments(PUT "" "TIMEOUT" "LIBRARIES;INCLUDE_DIRS;LABELS" ${ARGN})

    add_executable(${name} ${source})
    # Shared assertion header (tests/test_assertions.h) is always visible.
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/tests)
    if(PUT_LIBRARIES)
        target_link_libraries(${name} PRIVATE ${PUT_LIBRARIES})
    endif()
    if(PUT_INCLUDE_DIRS)
        target_include_directories(${name} PRIVATE ${PUT_INCLUDE_DIRS})
    endif()
    project_set_warnings(${name})
    add_test(NAME ${name} COMMAND ${name})
    if(PUT_TIMEOUT)
        set_tests_properties(${name} PROPERTIES TIMEOUT ${PUT_TIMEOUT})
    endif()
    if(PUT_LABELS)
        set_tests_properties(${name} PROPERTIES LABELS ${PUT_LABELS})
    endif()
endfunction()

# project_add_integration_test(<name> <script> <timeout> [args...])
function(project_add_integration_test name script timeout)
    add_test(
        NAME ${name}
        COMMAND bash ${script} ${ARGN}
    )
    set_tests_properties(${name} PROPERTIES TIMEOUT ${timeout} LABELS integration)
endfunction()

find_package(Threads REQUIRED)
find_path(ZSTD_INCLUDE_DIR NAMES zstd.h REQUIRED)
find_library(ZSTD_LIBRARY NAMES zstd libzstd REQUIRED)

add_library(minikv_zstd INTERFACE)
target_include_directories(minikv_zstd INTERFACE "${ZSTD_INCLUDE_DIR}")
target_link_libraries(minikv_zstd INTERFACE "${ZSTD_LIBRARY}")
add_library(MiniKV::zstd ALIAS minikv_zstd)

add_library(minikv_core
    src/status.cpp
    src/coding.cpp
    src/crc32c.cpp
    src/write_batch.cpp
    src/arena.cpp
    src/compaction_picker.cpp
    src/segmented_wal.cpp
    src/file_io.cpp
    src/fault_injection.cpp
    src/tcp_protocol.cpp
    src/snapshot.cpp
    src/wal.cpp
    src/skiplist.cpp
    src/memtable.cpp
    src/file_lock.cpp
    src/bloom_filter.cpp
    src/block_cache.cpp
    src/table_cache.cpp
    src/manifest.cpp
    src/iterator.cpp
    src/version_set.cpp
    src/sstable.cpp
    src/db.cpp
    src/db_background.cpp
)
add_library(MiniKV::core ALIAS minikv_core)
target_include_directories(minikv_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(minikv_core PUBLIC Threads::Threads PRIVATE MiniKV::zstd)
target_compile_features(minikv_core PUBLIC cxx_std_20)
project_set_warnings(minikv_core)

if(MINIKV_BUILD_EXAMPLES)
    add_executable(minikv-cli apps/minikv_cli/main.cpp)
    target_link_libraries(minikv-cli PRIVATE MiniKV::core)
    project_set_warnings(minikv-cli)

    add_executable(minikv-inspect apps/minikv_inspect/main.cpp)
    target_link_libraries(minikv-inspect PRIVATE MiniKV::core)
    project_set_warnings(minikv-inspect)

    add_executable(minikv-mvcc-demo apps/minikv_mvcc_demo/main.cpp)
    target_link_libraries(minikv-mvcc-demo PRIVATE MiniKV::core)
    project_set_warnings(minikv-mvcc-demo)

    add_executable(minikv-concurrency-demo apps/minikv_concurrency_demo/main.cpp)
    target_link_libraries(minikv-concurrency-demo PRIVATE MiniKV::core)
    project_set_warnings(minikv-concurrency-demo)

    add_executable(minikv-write-benchmark apps/minikv_write_benchmark/main.cpp)
    target_link_libraries(minikv-write-benchmark PRIVATE MiniKV::core)
    project_set_warnings(minikv-write-benchmark)

    add_executable(minikv-io-info apps/minikv_io_info/main.cpp)
    target_link_libraries(minikv-io-info PRIVATE MiniKV::core)
    project_set_warnings(minikv-io-info)

    add_executable(minikv-benchmark apps/minikv_benchmark/main.cpp)
    target_link_libraries(minikv-benchmark PRIVATE MiniKV::core)
    project_set_warnings(minikv-benchmark)

    add_executable(minikv-read-path-benchmark apps/minikv_read_path_benchmark/main.cpp)
    target_link_libraries(minikv-read-path-benchmark PRIVATE MiniKV::core)
    project_set_warnings(minikv-read-path-benchmark)

    add_executable(minikv-compaction-benchmark apps/minikv_compaction_benchmark/main.cpp)
    target_link_libraries(minikv-compaction-benchmark PRIVATE MiniKV::core)
    project_set_warnings(minikv-compaction-benchmark)

    add_executable(minikv-workload-benchmark apps/minikv_workload_benchmark/main.cpp)
    target_link_libraries(minikv-workload-benchmark PRIVATE MiniKV::core)
    project_set_warnings(minikv-workload-benchmark)

    add_executable(minikv-soak apps/minikv_soak/main.cpp)
    target_link_libraries(minikv-soak PRIVATE MiniKV::core)
    project_set_warnings(minikv-soak)

    add_executable(minikv-server apps/minikv_server/main.cpp)
    target_link_libraries(minikv-server PRIVATE MiniKV::core)
    project_set_warnings(minikv-server)

    add_executable(minikv-crash-worker apps/minikv_crash_worker/main.cpp)
    target_link_libraries(minikv-crash-worker PRIVATE MiniKV::core)
    project_set_warnings(minikv-crash-worker)
endif()

if(MINIKV_BUILD_TESTS AND BUILD_TESTING)
    set(MINIKV_CORE_TESTS
        coding
        crc32c
        write_batch
        skiplist
        memtable
        wal_roundtrip
        wal_truncated_tail
        db_wal_tail_reopen
        wal_corruption
        db_recovery
        db_delete_recovery
        db_scan
        db_lock
        data_block
        prefix_compression
        restart_point
        sstable_roundtrip
        sstable_compression
        sstable_corruption
        db_flush_recovery
        memtable_sstable_get
        db_scan_merge
        db_auto_flush
        bloom_filter
        block_cache
        block_cache_sharded
        table_cache
        manifest_roundtrip
        sstable_bloom_cache
        db_manifest_recovery
        iterator_merge
        version_set
        manifest_v2_level
        db_compaction
        db_compaction_recovery
        db_compression_recovery
        db_compaction_split
        db_auto_compaction
        skiplist_mvcc
        sstable_mvcc
        db_snapshot
        db_snapshot_scan
        db_snapshot_compaction
        db_snapshot_foreign
        db_group_commit
        db_group_writebatch_sequence
        db_background_flush
        db_write_stall
        db_background_compaction
        db_close_drain
        db_close_idempotent
        db_persisted_boundary_recovery
        db_close_writer_queue_drain
        arena
        compaction_picker
        sstable_lazy_iterator
        segmented_wal
        checkpoint
        file_io
        fault_injection
        tcp_protocol
        skiplist_arena
        db_leveled_partial_compaction
        db_leveled_multilevel
        sstable_builder_streaming
        db_fault_injection
        db_orphan_cleanup
        iterator_reverse
        db_scan_reverse
        db_differential
        sstable_restart_bsearch
        db_oversized_isolation
    )
    foreach(test_name IN LISTS MINIKV_CORE_TESTS)
        project_add_unit_test(minikv_${test_name}_test tests/${test_name}_test.cpp
            LIBRARIES MiniKV::core INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    endforeach()
    if(MINIKV_BUILD_EXAMPLES)
        project_add_integration_test(minikv_health_stats_integration_test
            ${PROJECT_SOURCE_DIR}/scripts/run_minikv_health_stats_demo.sh 30
            $<TARGET_FILE:minikv-server> 17777)
        add_test(NAME minikv_workload_benchmark_smoke COMMAND minikv-workload-benchmark ${CMAKE_CURRENT_BINARY_DIR}/workload-smoke readrandom 200 200 32 2 0)
        set_tests_properties(minikv_workload_benchmark_smoke PROPERTIES TIMEOUT 30)
    endif()
endif()

if(MINIKV_BUILD_FUZZERS)
    foreach(fuzzer_name IN ITEMS tcp_protocol wal sstable)
        add_executable(minikv_${fuzzer_name}_fuzz fuzz/${fuzzer_name}_fuzz.cpp)
        target_link_libraries(minikv_${fuzzer_name}_fuzz PRIVATE MiniKV::core)
        target_compile_options(minikv_${fuzzer_name}_fuzz PRIVATE
            -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
        target_link_options(minikv_${fuzzer_name}_fuzz PRIVATE
            -fsanitize=fuzzer,address,undefined)
        project_set_warnings(minikv_${fuzzer_name}_fuzz)
    endforeach()
endif()
