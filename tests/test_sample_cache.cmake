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
function(check_reuse diagnostic)
    unset(ENV{SMARTWAVE_CACHE_DIR})
    query(0 "" ${ARGN})
    set(direct "${response}")
    set(ENV{SMARTWAVE_CACHE_DIR} "${cache}")
    query(0 "" ${ARGN})
    if(NOT response STREQUAL direct OR NOT log MATCHES "${diagnostic}")
        message(FATAL_ERROR "${ARGN}: expected ${diagnostic} and ${direct}, got ${log} ${response}")
    endif()
    if(diagnostic MATCHES "^hit" AND log MATCHES "stored")
        message(FATAL_ERROR "Hit rewrote cached data: ${log}")
    endif()
endfunction()
set(source [=[$timescale 1ns $end
$scope module tb $end
$var wire 1 ! clk $end
$var wire 65 " bus $end
$var wire 1 !! idle $end
$var wire 8 aa extra $end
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
b10100101 aa
]=])
file(WRITE "${trace}" "${source}")
query(0 [=["rows":[[1,null],[3,"0x10000000000000001"],[5,"00000000000000000000000000000000000000000000000000000000000000x1z"]]=]
    "${trace}" sample clk bus --compact)
if(NOT log MATCHES "stored")
    message(FATAL_ERROR "Cache write failed: ${log}")
endif()
query(0 [=["event_time":2,"value_text":"0x10000000000000001"]=] "${trace}" context 3 clk bus --compact)
if(NOT log MATCHES "hit reused=2 parsed=0 catalog=cached")
    message(FATAL_ERROR "Expected cross-command reuse: ${log}")
endif()
file(GLOB entries "${cache}/*.swc")
list(LENGTH entries count)
if(NOT count EQUAL 2)
    message(FATAL_ERROR "Expected two independent cached signals, got ${entries}")
endif()
list(GET entries 0 damaged)
file(APPEND "${damaged}" "damage")
query(0 [=["value_text":"0x10000000000000001"]=] "${trace}" context 3 clk bus --compact)
if(NOT log MATCHES "partial miss reused=1 parsed=1" OR NOT log MATCHES "stored")
    message(FATAL_ERROR "Damaged entry was not rebuilt: ${log}")
endif()
check_reuse("hit reused=2 parsed=0 catalog=cached" "${trace}" context 5 tb.bus clk bus --compact)
# A damaged selector index must trigger catalog validation without losing valid events.
file(GLOB indexes "${cache}/*.swi")
if(NOT indexes)
    message(FATAL_ERROR "Missing selector indexes")
endif()
foreach(index IN LISTS indexes)
    file(APPEND "${index}" "damage")
endforeach()
check_reuse("hit reused=2 parsed=0 catalog=source" "${trace}" context 3 bus clk)
check_reuse("hit reused=2 parsed=0 catalog=cached" "${trace}" context 3 tb.clk bus)
string(REPLACE "00001 \"" "00010 \"" modified "${source}")
file(WRITE "${trace}" "${modified}")
query(0 [=["value_text":"0x10000000000000002"]=] "${trace}" context 3 clk bus --compact)
if(NOT log MATCHES "miss reused=0 parsed=2")
    message(FATAL_ERROR "Stale cache hit: ${log}")
endif()
check_reuse("hit reused=1 parsed=0" "${trace}" context 3 bus)
check_reuse("partial miss reused=2 parsed=2" "${trace}" context 5 extra bus idle clk)
check_reuse("hit reused=2 parsed=0" "${trace}" context 5 idle extra)
check_reuse("miss" "${trace}" info)
check_reuse("hit" "${trace}" info)
check_reuse("hit reused=1 parsed=0" "${trace}" context 3 tb.bus)

set(aliases "${fixtures}/context.vcd")
check_reuse("miss reused=0 parsed=2" "${aliases}" context 20 clk tb.a.ready)
check_reuse("hit reused=2 parsed=0" "${aliases}" context 10 a.ready clock_alias clk --around 3)
check_reuse("hit reused=1 parsed=0" "${aliases}" context 20 clock_alias)
query(1 SIGNAL_AMBIGUOUS "${aliases}" context 5 ready)
check_reuse("partial miss reused=1 parsed=1" "${aliases}" context 20 b.ready clock_alias)
check_reuse("hit reused=2 parsed=0 catalog=cached" "${aliases}" context 10 clk clock_alias a.ready)
query(1 SIGNAL_AMBIGUOUS "${aliases}" context 5 ready)

check_reuse("miss reused=0 parsed=2" "${fst}" context 30 state clk)
check_reuse("partial miss reused=2 parsed=3" "${fst}" sample ${signals} --compact)
check_reuse("hit reused=2 parsed=0 catalog=cached" "${fst}" context 30 tb.data tb.valid)
query(0 "${expected}" "${fst}" sample ${signals} --compact)
if(NOT log MATCHES "hit")
    message(FATAL_ERROR "Expected FST cache hit")
endif()
check_reuse("miss reused=0 parsed=2" "${vcd}" sample clk valid)
check_reuse("partial miss reused=2 parsed=1" "${vcd}" find --clock clk --where "valid && ready")
check_reuse("hit reused=3 parsed=0" "${vcd}" find --clock clk --where "valid && ready" --timeline)
check_reuse("hit reused=2 parsed=0 catalog=cached" "${vcd}" find --clock tb.clk --edge any --where "valid == prev(clk)" --timeline)
check_reuse("hit reused=3 parsed=0" "${fst}" context --clock clk --cycle 1 data state --timeline)
check_reuse("partial miss reused=3 parsed=1" diff "${vcd}" "${fst}" --clock clk --signals ready data valid)
check_reuse("hit reused=4 parsed=0" diff "${vcd}" "${fst}" --clock clk --signals valid data ready)

# A cached default must not silently turn a unitless trace into a 1ps trace.
string(REPLACE "$timescale 1ns $end" "" unitless "${source}")
file(WRITE "${trace}" "${unitless}")
query(0 [=["time":3,]=] "${trace}" context 3 bus)
query(1 "no declared timescale" "${trace}" context 3ps bus)
if(NOT log MATCHES "hit")
    message(FATAL_ERROR "Expected cache reuse for unitless trace: ${log}")
endif()

# Same-length header edit makes a formerly unique selector ambiguous.
string(REPLACE "65 \" bus" "65 \" clk" duplicate "${source}")
file(WRITE "${trace}" "${source}")
query(0 "tb.clk" "${trace}" context 3 clk)
check_reuse("catalog=cached" "${trace}" context 3 clk)
file(WRITE "${trace}" "${duplicate}")
query(1 SIGNAL_AMBIGUOUS "${trace}" context 3 clk)

# Guard the fast path on a large catalog without imposing a machine-specific time limit.
set(header "$scope module tb $end\n")
foreach(i RANGE 1 10000)
    string(APPEND header "$var wire 1 s${i} sig${i} $end\n")
endforeach()
file(WRITE "${trace}" "${header}$upscope $end\n$enddefinitions $end\n#0\n0s1\n1s10000\n")
query(0 "tb.sig10000" "${trace}" context 0 sig1 sig10000)
check_reuse("hit reused=2 parsed=0 catalog=cached" "${trace}" context 0 tb.sig10000 sig1)
check_reuse("hit reused=1 parsed=0 catalog=cached" "${trace}" context 0 sig1)
file(REMOVE "${trace}")
file(REMOVE_RECURSE "${cache}")
