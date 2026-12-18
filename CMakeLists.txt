cmake_minimum_required(VERSION 3.16)

project(SmartWave
    VERSION 0.3.0
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

# Vendored gtkwave FST library (MIT). Compiled as a separate static lib so the
# C-only sources can keep their language-specific warnings settings.
add_library(smartwave_fst STATIC
    third_party/fst/fastlz.c
    third_party/fst/fstapi.c
    third_party/fst/lz4.c
)
target_include_directories(smartwave_fst PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fst)
# Suppress noisy warnings inside vendored upstream code; treat as a black box.
target_compile_options(smartwave_fst PRIVATE -w)
# fst sources rely on POSIX (mmap, etc.) and zlib for the `repack on close` path.
find_package(ZLIB REQUIRED)
target_link_libraries(smartwave_fst PUBLIC ZLIB::ZLIB)
# Enable extended fseek/ftell helpers used by fstapi.c on 32-bit hosts;
# harmless on 64-bit Linux.
target_compile_definitions(smartwave_fst PRIVATE
    _FILE_OFFSET_BITS=64
    _LARGEFILE_SOURCE
    "FST_CONFIG_INCLUDE=\"fst_config.h\""
)

option(SMARTWAVE_WITH_DUCKDB "Build SmartWave with DuckDB embedded SQL support" ON)
set(SMARTWAVE_DUCKDB_VERSION "1.4.4" CACHE STRING "DuckDB release version")

if(SMARTWAVE_WITH_DUCKDB)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|AMD64")
        set(SMARTWAVE_DUCKDB_PLATFORM "linux-amd64")
    else()
        message(FATAL_ERROR "Bundled DuckDB is currently configured only for Linux x86_64")
    endif()

    set(SMARTWAVE_DUCKDB_URL
        "https://github.com/duckdb/duckdb/releases/download/v${SMARTWAVE_DUCKDB_VERSION}/libduckdb-${SMARTWAVE_DUCKDB_PLATFORM}.zip"
    )
    set(SMARTWAVE_DUCKDB_ZIP
        "${CMAKE_BINARY_DIR}/_deps/duckdb/libduckdb-${SMARTWAVE_DUCKDB_PLATFORM}-${SMARTWAVE_DUCKDB_VERSION}.zip"
    )
    set(SMARTWAVE_DUCKDB_DIR
        "${CMAKE_BINARY_DIR}/_deps/duckdb/libduckdb-${SMARTWAVE_DUCKDB_PLATFORM}-${SMARTWAVE_DUCKDB_VERSION}"
    )
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/_deps/duckdb")
    if(NOT EXISTS "${SMARTWAVE_DUCKDB_ZIP}")
        file(DOWNLOAD
            "${SMARTWAVE_DUCKDB_URL}"
            "${SMARTWAVE_DUCKDB_ZIP}"
            EXPECTED_HASH SHA256=09cc288295964d897b47665d1898e16e8ef176cae9ea615797fc136eae15bd5d
            SHOW_PROGRESS
        )
    endif()
    if(NOT EXISTS "${SMARTWAVE_DUCKDB_DIR}/duckdb.hpp")
        file(MAKE_DIRECTORY "${SMARTWAVE_DUCKDB_DIR}")
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E tar xzf "${SMARTWAVE_DUCKDB_ZIP}"
            WORKING_DIRECTORY "${SMARTWAVE_DUCKDB_DIR}"
            COMMAND_ERROR_IS_FATAL ANY
        )
    endif()

    add_library(duckdb::duckdb SHARED IMPORTED)
    set_target_properties(duckdb::duckdb PROPERTIES
        IMPORTED_LOCATION "${SMARTWAVE_DUCKDB_DIR}/libduckdb.so"
        INTERFACE_INCLUDE_DIRECTORIES "${SMARTWAVE_DUCKDB_DIR}"
    )
endif()

add_library(smartwave_core
    src/core/Waveform.cpp
    src/core/Error.cpp
    src/vcd/VcdParser.cpp
    src/fst/FstParser.cpp
    src/sql/SqlEngine.cpp
)

if(SMARTWAVE_WITH_DUCKDB)
    target_sources(smartwave_core PRIVATE
        src/sql/DuckDbEngine.cpp
    )
    target_compile_definitions(smartwave_core PUBLIC SMARTWAVE_WITH_DUCKDB=1)
    target_link_libraries(smartwave_core PUBLIC duckdb::duckdb)
else()
    target_compile_definitions(smartwave_core PUBLIC SMARTWAVE_WITH_DUCKDB=0)
endif()

target_link_libraries(smartwave_core PUBLIC smartwave_fst)

target_include_directories(smartwave_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(smartwave_core
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

add_library(smartwave_cli
    src/cli/Cli.cpp
    src/cli/ClockQuery.cpp
    src/cli/QueryTime.cpp
    src/cli/WaveformDiff.cpp
    src/cli/WaveformCache.cpp
)

target_link_libraries(smartwave_cli
    PUBLIC
        smartwave_core
)

target_compile_definitions(smartwave_cli PRIVATE SMARTWAVE_VERSION="${PROJECT_VERSION}")

target_compile_options(smartwave_cli
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

add_executable(smartwave
    src/main.cpp
)

target_link_libraries(smartwave
    PRIVATE
        smartwave_cli
)

target_compile_options(smartwave
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
)

# ---- Install layout ----
# bin/smartwave  finds  lib/libduckdb.so  via RUNPATH=$ORIGIN/../lib, so the
# whole tree relocates with `cp -r`/`tar`/`mv` and works from any prefix.
include(GNUInstallDirs)

set_target_properties(smartwave PROPERTIES
    INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}"
    BUILD_WITH_INSTALL_RPATH FALSE
)

install(TARGETS smartwave
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

if(SMARTWAVE_WITH_DUCKDB)
    install(FILES "${SMARTWAVE_DUCKDB_DIR}/libduckdb.so"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )
endif()

install(FILES LICENSE NOTICE README.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
)

# AI-agent skill: ships next to the binary so users can `cp -r` it into
# ~/.claude/skills/ to teach any Claude-Code-compatible agent how to use
# SmartWave without reading the README from scratch.
install(DIRECTORY .claude/skills/smartwave
    DESTINATION ${CMAKE_INSTALL_DATADIR}/SmartWave/skill
    FILES_MATCHING PATTERN "SKILL.md"
)

enable_testing()

add_test(NAME cli_help_version COMMAND smartwave --help)
string(REPLACE "." "[.]" version_pattern "${PROJECT_VERSION}")
set_tests_properties(cli_help_version PROPERTIES PASS_REGULAR_EXPRESSION "^SmartWave ${version_pattern}\n")

add_test(
    NAME cli_context
    COMMAND ${CMAKE_COMMAND} -DSMARTWAVE=$<TARGET_FILE:smartwave>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_context.cmake
)

add_test(
    NAME cli_clock
    COMMAND ${CMAKE_COMMAND} -DSMARTWAVE=$<TARGET_FILE:smartwave>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_clock.cmake
)

add_test(
    NAME cli_diff
    COMMAND ${CMAKE_COMMAND} -DSMARTWAVE=$<TARGET_FILE:smartwave>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_diff.cmake
)

add_test(
    NAME cli_sample_cache
    COMMAND ${CMAKE_COMMAND} -DSMARTWAVE=$<TARGET_FILE:smartwave>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_sample_cache.cmake
)

add_executable(smartwave_core_tests
    tests/test_waveform_core.cpp
)

target_link_libraries(smartwave_core_tests
    PRIVATE
        smartwave_core
)

target_compile_options(smartwave_core_tests
    PRIVATE
        -UNDEBUG
        -Wall
        -Wextra
        -Wpedantic
)

add_test(
    NAME core_queries
    COMMAND smartwave_core_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd
)

add_test(
    NAME cli_info
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd info
)
set_tests_properties(cli_info PROPERTIES
    PASS_REGULAR_EXPRESSION "\"signal_count\":5"
)

add_test(
    NAME cli_value_at
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd value-at tb.state 12
)
set_tests_properties(cli_value_at PROPERTIES
    PASS_REGULAR_EXPRESSION "\"value_int\":5"
)

add_test(
    NAME cli_intervals_where
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd intervals-where tb.state 0x5 0 30
)
set_tests_properties(cli_intervals_where PROPERTIES
    PASS_REGULAR_EXPRESSION "\"begin_time\":10"
)

add_test(
    NAME cli_schema
    COMMAND smartwave --schema
)
set_tests_properties(cli_schema PROPERTIES
    PASS_REGULAR_EXPRESSION "\"tables\""
)

add_test(
    NAME cli_sql_signals
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT path FROM signals WHERE path = 'tb.state'"
)
set_tests_properties(cli_sql_signals PROPERTIES
    PASS_REGULAR_EXPRESSION "\"path\":\"tb.state\""
)

add_test(
    NAME cli_sql_waveform_info
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT duration_ticks, signal_count FROM waveform_info"
)
set_tests_properties(cli_sql_waveform_info PROPERTIES
    PASS_REGULAR_EXPRESSION "\"duration_ticks\":30"
)

add_test(
    NAME cli_sql_value_at
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT value_int FROM value_at('tb.state', 12)"
)
set_tests_properties(cli_sql_value_at PROPERTIES
    PASS_REGULAR_EXPRESSION "\"value_int\":5"
)

add_test(
    NAME cli_sql_snapshot
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT count(*) AS n FROM snapshot(15)"
)
set_tests_properties(cli_sql_snapshot PROPERTIES
    PASS_REGULAR_EXPRESSION "\"n\":5"
)

add_test(
    NAME cli_sql_changes_of
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT time, value_int FROM changes_of('tb.state', 0, 30) WHERE time = 20"
)
set_tests_properties(cli_sql_changes_of PROPERTIES
    PASS_REGULAR_EXPRESSION "\"value_int\":3"
)

add_test(
    NAME cli_sql_intervals
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT begin_time, end_time, value_int FROM intervals('tb.state', 0, 30) WHERE begin_time = 10"
)
set_tests_properties(cli_sql_intervals PROPERTIES
    PASS_REGULAR_EXPRESSION "\"end_time\":20"
)

add_test(
    NAME cli_sql_intervals_where
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT begin_time, end_time FROM intervals_where('tb.state', 5, 0, 30) ORDER BY begin_time"
)
set_tests_properties(cli_sql_intervals_where PROPERTIES
    PASS_REGULAR_EXPRESSION "\"begin_time\":25"
)

add_test(
    NAME cli_sql_first_change_after
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT time, value_int FROM first_change_after('tb.state', 20)"
)
set_tests_properties(cli_sql_first_change_after PROPERTIES
    PASS_REGULAR_EXPRESSION "\"time\":25"
)

add_test(
    NAME cli_sql_edges
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT time FROM edges('tb.clk', 'rising', 0, 30) WHERE time = 20"
)
set_tests_properties(cli_sql_edges PROPERTIES
    PASS_REGULAR_EXPRESSION "\"time\":20"
)

add_test(
    NAME cli_sql_changed_between
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT path FROM changed_between(11, 16)"
)
set_tests_properties(cli_sql_changed_between PROPERTIES
    PASS_REGULAR_EXPRESSION "\"path\":\"tb.ready\""
)

# ---- Product hardening tests ----

# Wrapper format: every SQL response must include columns/rows/row_count/truncated.
add_test(
    NAME cli_sql_wrapper_shape
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT 1 AS one"
)
set_tests_properties(cli_sql_wrapper_shape PROPERTIES
    PASS_REGULAR_EXPRESSION "\"columns\":\\[.*\"row_count\":1.*\"truncated\":false"
)

# DROP / write statements are rejected by the SQL guard.
add_test(
    NAME cli_sql_guard_rejects_drop
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "DROP TABLE signals"
)
set_tests_properties(cli_sql_guard_rejects_drop PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"SQL_WRITE_REJECTED\""
)

# Multi-statement input is rejected even if both halves are SELECT.
add_test(
    NAME cli_sql_guard_rejects_multi
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT 1; SELECT 2"
)
set_tests_properties(cli_sql_guard_rejects_multi PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"SQL_MULTI_STATEMENT\""
)

# EXPLAIN is read-only and must be allowed.
add_test(
    NAME cli_sql_guard_allows_explain
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "EXPLAIN SELECT 1"
)
set_tests_properties(cli_sql_guard_allows_explain PROPERTIES
    PASS_REGULAR_EXPRESSION "\"truncated\":false"
)

# --limit caps row output and surfaces truncated=true.
add_test(
    NAME cli_sql_limit_truncates
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT path FROM signals" --limit 2
)
set_tests_properties(cli_sql_limit_truncates PROPERTIES
    PASS_REGULAR_EXPRESSION "\"row_count\":2.*\"truncated\":true"
)

# --schema must advertise the table_functions list and the read-only constraint.
add_test(
    NAME cli_schema_describes_constraints
    COMMAND smartwave --schema
)
set_tests_properties(cli_schema_describes_constraints PROPERTIES
    PASS_REGULAR_EXPRESSION "table_functions.*default_row_limit.*read-only"
)

# Real-valued VCD signals are no longer dropped: their literal text shows up.
add_test(
    NAME cli_real_value_preserved
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/real_string.vcd sql "SELECT value_text FROM changes_of('tb.analog_v', 0, 30) ORDER BY time"
)
set_tests_properties(cli_real_value_preserved PROPERTIES
    PASS_REGULAR_EXPRESSION "\"value_text\":\"-2.25\""
)

# String-valued VCD signals are preserved with their literal quoted form.
add_test(
    NAME cli_string_value_preserved
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/real_string.vcd sql "SELECT count(*) AS n FROM changes_of('tb.label', 0, 30)"
)
set_tests_properties(cli_string_value_preserved PROPERTIES
    PASS_REGULAR_EXPRESSION "\"n\":3"
)

# ---- Structured-error JSON shape ----

# CLI signal-not-found surfaces SIGNAL_NOT_FOUND (native command path).
add_test(
    NAME cli_error_signal_not_found_native
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd value-at tb.does_not_exist 0
)
set_tests_properties(cli_error_signal_not_found_native PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"SIGNAL_NOT_FOUND\""
)

# SQL signal-not-found is unwrapped from DuckDB's wrapper to the same code.
add_test(
    NAME cli_error_signal_not_found_sql
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT * FROM value_at('tb.does_not_exist', 10)"
)
set_tests_properties(cli_error_signal_not_found_sql PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"SIGNAL_NOT_FOUND\""
)

# Missing VCD file surfaces FILE_NOT_FOUND.
add_test(
    NAME cli_error_file_not_found
    COMMAND smartwave /nonexistent/file.vcd info
)
set_tests_properties(cli_error_file_not_found PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"FILE_NOT_FOUND\""
)

# Missing argv surfaces USAGE_ERROR.
add_test(
    NAME cli_error_usage
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd value-at
)
set_tests_properties(cli_error_usage PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"USAGE_ERROR\""
)

# --schema includes the errors section so AI agents can map codes to recovery.
add_test(
    NAME cli_schema_lists_error_codes
    COMMAND smartwave --schema
)
set_tests_properties(cli_schema_lists_error_codes PROPERTIES
    PASS_REGULAR_EXPRESSION "\"errors\".*SIGNAL_NOT_FOUND.*SQL_WRITE_REJECTED"
)

# ---- Cross-simulator dialect fixtures (Verilator + Icarus) ----

# Verilator dialect: TOP-prefixed scopes, "wire" type, compact $timescale.
add_test(
    NAME cli_dialect_verilator_info
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dialects/verilator.vcd info
)
set_tests_properties(cli_dialect_verilator_info PROPERTIES
    PASS_REGULAR_EXPRESSION "\"signal_count\":7"
)

add_test(
    NAME cli_dialect_verilator_signal_path
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dialects/verilator.vcd value-at TOP.dialect_tb.u_inner.counter 5
)
set_tests_properties(cli_dialect_verilator_signal_path PROPERTIES
    PASS_REGULAR_EXPRESSION "\"path\":\"TOP.dialect_tb.u_inner.counter\""
)

# Icarus dialect: no TOP wrapper, "reg" type, multi-line $timescale, $comment in data.
add_test(
    NAME cli_dialect_iverilog_info
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dialects/iverilog.vcd info
)
set_tests_properties(cli_dialect_iverilog_info PROPERTIES
    PASS_REGULAR_EXPRESSION "\"signal_count\":7"
)

add_test(
    NAME cli_dialect_iverilog_real
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dialects/iverilog.vcd value-at dialect_tb.u_inner.analog 4
)
set_tests_properties(cli_dialect_iverilog_real PROPERTIES
    PASS_REGULAR_EXPRESSION "\"path\":\"dialect_tb.u_inner.analog\""
)

# Comment blocks in the data section must not leak fake signals into the catalog.
add_test(
    NAME cli_data_section_comment_safe
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/comment_in_data.vcd info
)
set_tests_properties(cli_data_section_comment_safe PROPERTIES
    PASS_REGULAR_EXPRESSION "\"signal_count\":2.*\"change_count\":5"
)

# ---- FST input ----

# Round-trip via gtkwave's vcd2fst: the FST must yield the same metadata as
# the original VCD (same signals, same change_count, same duration_ticks).
add_test(
    NAME cli_fst_basic_info
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fst/basic.fst info
)
set_tests_properties(cli_fst_basic_info PROPERTIES
    PASS_REGULAR_EXPRESSION "\"duration_ticks\":30.*\"signal_count\":5"
)

add_test(
    NAME cli_fst_basic_value_at
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fst/basic.fst value-at tb.state 12
)
set_tests_properties(cli_fst_basic_value_at PROPERTIES
    PASS_REGULAR_EXPRESSION "\"value_int\":5"
)

# Same SQL surface works against FST input as VCD input.
add_test(
    NAME cli_fst_basic_sql_intervals
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fst/basic.fst sql "SELECT begin_time, end_time FROM intervals_where('tb.state', 5, 0, 30) ORDER BY begin_time"
)
set_tests_properties(cli_fst_basic_sql_intervals PROPERTIES
    PASS_REGULAR_EXPRESSION "\"begin_time\":25"
)

# Round-trip from the iverilog VCD (different scope/type conventions).
add_test(
    NAME cli_fst_dialect_info
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fst/dialect.fst info
)
set_tests_properties(cli_fst_dialect_info PROPERTIES
    PASS_REGULAR_EXPRESSION "\"signal_count\":7"
)

# FST signal paths must not include the trailing "[msb:lsb]" range, so paths
# returned by the signals listing can be passed back into queries verbatim.
add_test(
    NAME cli_fst_dialect_path_no_brackets
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fst/dialect.fst sql "SELECT begin_time FROM intervals_where('dialect_tb.state', 5, 0, 99999)"
)
set_tests_properties(cli_fst_dialect_path_no_brackets PROPERTIES
    PASS_REGULAR_EXPRESSION "\"begin_time\":10000"
)

# ---- sample_on: synchronous sampling on edges ----

# Sample state at every clk-posedge in [0,30]: 2 edges (t=5, t=20), state=0,3.
add_test(
    NAME cli_sql_sample_on_basic
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT time, value_int FROM sample_on('tb.clk', 'rising', 'tb.state', 0, 30) ORDER BY time"
)
set_tests_properties(cli_sql_sample_on_basic PROPERTIES
    PASS_REGULAR_EXPRESSION "\"time\":20.*\"value_int\":3"
)

# Sample count must equal edge count for the trigger.
add_test(
    NAME cli_sql_sample_on_any_edge_count
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT count(*) AS n FROM sample_on('tb.clk', 'any', 'tb.state', 0, 30)"
)
set_tests_properties(cli_sql_sample_on_any_edge_count PROPERTIES
    PASS_REGULAR_EXPRESSION "\"n\":3"
)

# Unknown trigger signal raises SIGNAL_NOT_FOUND through the sample_on bind.
add_test(
    NAME cli_sql_sample_on_unknown_trigger
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT * FROM sample_on('tb.nope', 'rising', 'tb.state', 0, 30)"
)
set_tests_properties(cli_sql_sample_on_unknown_trigger PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"SIGNAL_NOT_FOUND\""
)

# Unknown target signal also raises SIGNAL_NOT_FOUND.
add_test(
    NAME cli_sql_sample_on_unknown_target
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT * FROM sample_on('tb.clk', 'rising', 'tb.nope', 0, 30)"
)
set_tests_properties(cli_sql_sample_on_unknown_target PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"SIGNAL_NOT_FOUND\""
)

# Same surface works on FST input (round-tripped through vcd2fst).
add_test(
    NAME cli_sql_sample_on_fst
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fst/basic.fst sql "SELECT time, value_int FROM sample_on('tb.clk', 'rising', 'tb.state', 0, 30) ORDER BY time"
)
set_tests_properties(cli_sql_sample_on_fst PROPERTIES
    PASS_REGULAR_EXPRESSION "\"time\":20.*\"value_int\":3"
)

# --schema must advertise sample_on so AI agents discover it.
add_test(
    NAME cli_schema_lists_sample_on
    COMMAND smartwave --schema
)
set_tests_properties(cli_schema_lists_sample_on PROPERTIES
    PASS_REGULAR_EXPRESSION "\"name\":\"sample_on\""
)

# ---- search_intervals: predicate-driven multi-signal interval search ----

# Canonical handshake query the project README has been promising since v0.1.
add_test(
    NAME cli_sql_search_intervals_handshake
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT begin_time, end_time FROM search_intervals('tb.valid = 1 AND tb.ready = 1', 0, 30)"
)
set_tests_properties(cli_sql_search_intervals_handshake PROPERTIES
    PASS_REGULAR_EXPRESSION "\"begin_time\":15.*\"end_time\":30"
)

# Hex and binary literals are both supported and equivalent.
add_test(
    NAME cli_sql_search_intervals_hex
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT count(*) AS n FROM search_intervals('tb.state = 0x5', 0, 30)"
)
set_tests_properties(cli_sql_search_intervals_hex PROPERTIES
    PASS_REGULAR_EXPRESSION "\"n\":2"
)

add_test(
    NAME cli_sql_search_intervals_binary
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT count(*) AS n FROM search_intervals('tb.state = 0b0101', 0, 30)"
)
set_tests_properties(cli_sql_search_intervals_binary PROPERTIES
    PASS_REGULAR_EXPRESSION "\"n\":2"
)

# Inequality clauses are honoured by the intersection.
add_test(
    NAME cli_sql_search_intervals_neq
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT count(*) AS n FROM search_intervals('tb.state != 0', 0, 30)"
)
set_tests_properties(cli_sql_search_intervals_neq PROPERTIES
    PASS_REGULAR_EXPRESSION "\"n\":3"
)

# Malformed predicates surface with a dedicated SQL_PREDICATE_ERROR code.
add_test(
    NAME cli_sql_search_intervals_bad_predicate
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT * FROM search_intervals('tb.valid ?? 1', 0, 30)"
)
set_tests_properties(cli_sql_search_intervals_bad_predicate PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"SQL_PREDICATE_ERROR\""
)

# Unknown signal in predicate returns SIGNAL_NOT_FOUND, not a generic error.
add_test(
    NAME cli_sql_search_intervals_unknown_signal
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT * FROM search_intervals('tb.nope = 1', 0, 30)"
)
set_tests_properties(cli_sql_search_intervals_unknown_signal PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\":\"SIGNAL_NOT_FOUND\""
)

# Lateral-join failures now point AI agents at sample_on / search_intervals.
add_test(
    NAME cli_sql_lateral_hint_points_to_helpers
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/basic.vcd sql "SELECT (SELECT value_int FROM value_at('tb.state', e.time)) FROM edges('tb.clk', 'rising', 0, 30) e"
)
set_tests_properties(cli_sql_lateral_hint_points_to_helpers PROPERTIES
    PASS_REGULAR_EXPRESSION "Use sample_on.*search_intervals"
)

# --schema must advertise search_intervals.
add_test(
    NAME cli_schema_lists_search_intervals
    COMMAND smartwave --schema
)
set_tests_properties(cli_schema_lists_search_intervals PROPERTIES
    PASS_REGULAR_EXPRESSION "\"name\":\"search_intervals\""
)

# search_intervals on FST input gives the same result as on the source VCD.
add_test(
    NAME cli_sql_search_intervals_fst
    COMMAND smartwave ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fst/basic.fst sql "SELECT begin_time, end_time FROM search_intervals('tb.valid = 1 AND tb.ready = 1', 0, 30)"
)
set_tests_properties(cli_sql_search_intervals_fst PROPERTIES
    PASS_REGULAR_EXPRESSION "\"begin_time\":15.*\"end_time\":30"
)
