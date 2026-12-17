set(fixtures "${CMAKE_CURRENT_LIST_DIR}/fixtures")
unset(ENV{SMARTWAVE_CACHE_DIR})
function(query status expected)
    execute_process(COMMAND "${SMARTWAVE}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(FIND "${output}" "${expected}" found)
    if(NOT "${result}" STREQUAL "${status}" OR found EQUAL -1)
        message(FATAL_ERROR "${ARGN}: expected exit ${status} and ${expected}, got ${result}: ${output} ${diagnostics}")
    endif()
    set(response "${output}" PARENT_SCOPE)
    set(log "${diagnostics}" PARENT_SCOPE)
endfunction()

set(vcd "${fixtures}/basic.vcd")
set(fst "${fixtures}/fst/basic.fst")
set(signals clk valid ready state data)
query(0 [=["rows":[[5,"0","0","0000","0x0"],[20,"1","1","0011","0x11"]],"row_count":2,"truncated":false]=]
    "${vcd}" sample ${signals} --compact)
set(expected "${response}")
query(0 "${expected}" "${fst}" sample ${signals} --compact)
query(0 [=["rows":[[10,"0101"]]]=] "${vcd}" sample clk state --edge falling --begin 10 --end 10)
query(0 [=["rows":[[5,"0"]],"row_count":1,"truncated":true]=] "${vcd}" sample clk valid --edge any --limit 1)
query(0 [=["rows":[[20,"1"]],"row_count":1,"truncated":false]=] "${fst}" sample clk ready --begin 6 --limit 1)
query(0 [=["rows":[],"row_count":0,"truncated":false]=] "${vcd}" sample clk state --end 4)
query(1 "USAGE_ERROR" "${vcd}" sample clk state --limit 0)
query(1 "USAGE_ERROR" "${vcd}" sample clk state --begin 5 --end 4)
query(1 "USAGE_ERROR" "${vcd}" sample clk state --edge invalid)
query(1 "USAGE_ERROR" "${vcd}" sample clk clk)
query(1 "SIGNAL_AMBIGUOUS" "${fixtures}/context.vcd" sample clk ready)
query(0 [=["before":[[0,"0x0"]],"after":[[25,"0x22"]]]=] "${vcd}" context 10 data --compact)

string(RANDOM LENGTH 12 tag)
set(trace "${CMAKE_CURRENT_BINARY_DIR}/sample-${tag}.vcd")
set(cache "${CMAKE_CURRENT_BINARY_DIR}/cache-${tag}")
set(ENV{SMARTWAVE_CACHE_DIR} "${cache}")
set(ENV{SMARTWAVE_CACHE_DEBUG} "1")
set(source [=[$timescale 1ns $end
$scope module tb $end
$var wire 1 ! clk $end
$var wire 65 " bus $end
$upscope $end
$enddefinitions $end
#0
0!
#1
1!
#2
0!
b10000000000000000000000000000000000000000000000000000000000000001 "
#3
1!
#4
0!
b00000000x1z "
#5
1!
]=])
file(WRITE "${trace}" "${source}")
query(0 [=["rows":[[1,null],[3,"0x10000000000000001"],[5,"00000000000000000000000000000000000000000000000000000000000000x1z"]]=]
    "${trace}" sample clk bus --compact)
if(NOT log MATCHES "stored")
    message(FATAL_ERROR "Cache write failed: ${log}")
endif()
query(0 [=["event_time":2,"value_text":"0x10000000000000001"]=] "${trace}" context 3 clk bus --compact)
if(NOT log MATCHES "hit")
    message(FATAL_ERROR "Expected cross-command reuse: ${log}")
endif()
file(GLOB entries "${cache}/*.swc")
file(APPEND "${entries}" "damage")
query(0 [=["value_text":"0x10000000000000001"]=] "${trace}" context 3 clk bus --compact)
if(NOT log MATCHES "miss" OR NOT log MATCHES "stored")
    message(FATAL_ERROR "Damaged entry was not rebuilt: ${log}")
endif()
string(REPLACE "00001 \"" "00010 \"" modified "${source}")
file(WRITE "${trace}" "${modified}")
query(0 [=["value_text":"0x10000000000000002"]=] "${trace}" context 3 clk bus --compact)
if(NOT log MATCHES "miss")
    message(FATAL_ERROR "Stale cache hit: ${log}")
endif()
query(0 [=["path":"tb.bus"]=] "${trace}" context 3 bus)
if(NOT log MATCHES "miss")
    message(FATAL_ERROR "Selectors must distinguish cache entries")
endif()
query(0 "${expected}" "${fst}" sample ${signals} --compact)
query(0 "${expected}" "${fst}" sample ${signals} --compact)
if(NOT log MATCHES "hit")
    message(FATAL_ERROR "Expected FST cache hit")
endif()

# A cached default must not silently turn a unitless trace into a 1ps trace.
string(REPLACE "$timescale 1ns $end" "" unitless "${source}")
file(WRITE "${trace}" "${unitless}")
query(0 [=["time":3,]=] "${trace}" context 3 bus)
query(1 "no declared timescale" "${trace}" context 3ps bus)
if(NOT log MATCHES "hit")
    message(FATAL_ERROR "Expected cache reuse for unitless trace: ${log}")
endif()
file(REMOVE "${trace}")
file(REMOVE_RECURSE "${cache}")
