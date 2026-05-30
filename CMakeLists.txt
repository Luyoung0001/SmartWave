cmake_minimum_required(VERSION 3.16)

project(SmartWave
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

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
    src/vcd/VcdParser.cpp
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
)

target_link_libraries(smartwave_cli
    PUBLIC
        smartwave_core
)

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

enable_testing()

add_executable(smartwave_core_tests
    tests/test_waveform_core.cpp
)

target_link_libraries(smartwave_core_tests
    PRIVATE
        smartwave_core
)

target_compile_options(smartwave_core_tests
    PRIVATE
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
