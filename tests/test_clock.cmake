set(fixtures "${CMAKE_CURRENT_LIST_DIR}/fixtures")
unset(ENV{SMARTWAVE_CACHE_DIR})

function(check status expected file)
    execute_process(COMMAND "${SMARTWAVE}" "${fixtures}/${file}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(FIND "${output}" "${expected}" found)
    if(NOT "${result}" STREQUAL "${status}" OR found EQUAL -1)
        message(FATAL_ERROR "${file} ${ARGN}: expected ${status} and ${expected}, got ${result}: ${output} ${errors}")
    endif()
    set(response "${output}" PARENT_SCOPE)
endfunction()

check(0 [=["time":20,"signals":[{"path":"tb.state","width":4,"event_time":10,"value_text":"0101"]=]
    basic.vcd context 0.020us state --phase before)
check(0 "${response}" fst/basic.fst context 20000ps state --phase before)
check(0 [=["value_text":"0011"]=] basic.vcd value-at tb.state 20ns)
check(0 "${response}" basic.vcd value-at tb.state 0x14)
check(0 [=["time":10,]=] basic.vcd changes tb.state 0.01us 10ns)
check(0 [=["event_time":null,]=] basic.vcd context 0ns state --phase before)
check(0 [=["event_time":5,"value_text":"x"]=] context.vcd context 10ns a.ready --phase before)
check(0 [=["rows":[[15,null],[25,"0x1"]]]=] clock.vcd sample clk data --phase before --begin 0.15ns --end 250ps --compact)
check(0 [=["rows":[[15,"0x1"],[25,"0x3"]]]=] clock.vcd sample clk data --phase after --begin 150ps --end 25 --compact)
check(0 [=["rows":[[20,"0101"]]]=] fst/basic.fst sample clk state --phase before --begin 20ns --end 20ns)
check(0 [=["time":18446744073709551615,]=] basic.vcd value-at tb.state 18446744073709551615000ps)
foreach(t 0.5ns 1.2.3ns -1ns 5qs 2.0 18446744073709551616ns)
    check(1 USAGE_ERROR basic.vcd context ${t} state)
endforeach()

check(0 [=["rows":[[0,5,"0000"],[1,20,"0011"]]]=] basic.vcd context --clock clk --cycle 1 state)
check(0 "${response}" fst/basic.fst context --clock tb.clk --cycle 1 tb.state)
check(0 [=["rows":[[2,20,"0101"]]]=] basic.vcd context --clock clk --cycle 2 --cycle-base 1 state --phase before --around-cycles 0)
check(0 [=["cycle":0,"time":10,]=] basic.vcd context --cycle 0 --clock clk --edge falling state)
check(0 [=["cycle":2,"time":20,]=] basic.vcd context --clock clk --cycle 2 --edge any state)
check(0 [=["release_time":15,"cycle":0,"time":15,]=] clock.vcd context --clock clk --after-reset rst_n --cycle 0 data)
check(0 [=["release_time":15,"cycle":0,"time":25,]=] clock.vcd context --clock clk --after-reset rst_n --cycle 0 data --phase before)
check(1 "cycle outside" basic.vcd context --clock clk --cycle 2 data)
check(1 USAGE_ERROR basic.vcd context --cycle 0 state)
check(1 USAGE_ERROR basic.vcd context --clock clk --cycle 0 --cycle-base 1 state)
check(1 USAGE_ERROR basic.vcd context --clock clk --cycle 0 --phase bad state)
check(1 USAGE_ERROR basic.vcd context --clock clk --cycle 0 --after-reset state valid)
check(1 "no reset release" context.vcd context --clock clk --cycle 0 --after-reset b.ready a.ready)

set(find find --clock clk --after-reset rst_n)
check(0 [=["match":{"cycle":5,"time":65,"confirmed_cycle":7,"confirmed_time":85}]=]
    clock.vcd ${find} --where "valid && !ready" --first --consecutive 3 --around-cycles 1 data --compact)
check(0 [=["rows":[[6,75,"0x5","1","0","1"],[7,85,"0000x0z1","1","0","1"],[8,95,"0000x0z1","1","1","1"]]]=]
    clock.vcd ${find} --where "valid && !ready" --consecutive 3 --around-cycles 1 data --compact)
check(0 [=["match":null,]=] clock.vcd ${find} --where "valid && !ready" --consecutive 3 --end 840ps)
check(0 [=["match":{"cycle":1,"time":25,]=] clock.vcd ${find} --where "valid && !ready && changed(data)")
check(0 [=["match":{"cycle":1,"time":35,]=] clock.vcd ${find} --where "valid && !ready && changed(data)" --phase before)
check(0 [=["match":{"cycle":7,"time":85,]=] clock.vcd ${find} --where "changed(data)" --begin 50)
check(0 [=["match":{"cycle":7,"time":85,]=] clock.vcd ${find} --unknown data)
check(0 [=["match":null,]=] clock.vcd ${find} --where "ready != 1 && unknown(ready)")
check(0 [=["match":null,]=] clock.vcd find --clock clk --unknown data --end 15)
check(0 [=["rows":[[1,20,"1","0011"]]]=] basic.vcd find --clock clk --begin 20ns --end 20ns
    --where "valid && changed(state) && tb.state == 0x3 && state != 0b101")
check(0 [=["match":null,]=] basic.vcd find --clock clk --where "valid && !ready")
check(0 [=["release_time":2000,"match":{"cycle":0,"time":3000,]=] dialects/iverilog.vcd
    find --clock clk --after-reset rst --reset-active high --unknown flag --first)
check(0 "${response}" fst/dialect.fst find --clock clk --after-reset rst --reset-active high --unknown flag)
check(0 [=["match":{"cycle":5,"time":11000,]=] fst/dialect.fst find --clock clk --begin 10ns --unknown flag)
check(1 SIGNAL_AMBIGUOUS context.vcd find --clock clk --where ready)
check(1 SIGNAL_NOT_FOUND basic.vcd find --clock clk --where "changed(missing)")
check(1 USAGE_ERROR basic.vcd find --clock clk)
check(1 USAGE_ERROR basic.vcd find --clock clk --where valid --consecutive 0)
check(1 USAGE_ERROR basic.vcd find --clock clk --where valid --begin 11ns --end 10ns)
check(1 USAGE_ERROR real_string.vcd find --clock clk --where "changed(analog_v)")
foreach(expr "valid &&" "valid || ready" "changed()" "!(valid)" "state == 18446744073709551616" "state == 0b2")
    check(1 USAGE_ERROR basic.vcd find --clock clk --where "${expr}")
endforeach()

set(sync find --clock clk --phase before --compact)
check(0 [=["match":{"cycle":1,"time":15,]=] backpressure.vcd ${sync} --where "valid && !ready && changed(data)")
check(0 [=["match":{"cycle":3,"time":35,]=] backpressure.vcd ${sync} --where "prev(valid) && !prev(ready) && changed(data)")
check(0 [=["evidence":[[2,25,"1","0","0x2"],[3,35,"1","0","0x3"]]]=] backpressure.vcd ${sync}
    --begin 35 --around-cycles 0 --where "prev(valid) && !prev(ready) && changed(data)")
check(0 [=["evidence":[[1,15,"0x2"],[2,25,"0x2"],[3,35,"0x3"]]]=] backpressure.vcd ${sync}
    --where "prev(data, 2) == 2 && data != prev(data)")
check(0 [=["match":{"cycle":3,"time":35,]=] backpressure.vcd ${sync} --where "expected != data")
check(0 [=["match":{"cycle":3,"time":35,]=] backpressure.vcd ${sync} --where "prev(data,2) == expected")
check(0 [=["match":{"cycle":4,"time":45,]=] backpressure.vcd ${sync} --where "rose(ready)")
check(0 [=["match":{"cycle":1,"time":15,]=] backpressure.vcd ${sync} --where "fell(ready)")
check(0 [=["match":{"cycle":2,"time":25,]=] backpressure.vcd ${sync} --where "stable(data, 2)")
check(0 [=["match":null]=] backpressure.vcd ${sync} --begin 55 --where "stable(data, 2)")
check(0 [=["match":null]=] backpressure.vcd ${sync} --begin 55 --where "data != expected")
check(0 [=["match":null]=] backpressure.vcd ${sync} --begin 55 --where "rose(ready)")
check(0 [=["match":null]=] backpressure.vcd ${sync} --where "prev(data,18446744073709551615) != data")
check(0 [=["match":null]=] clock.vcd ${find} --begin 65 --end 65 --where "prev(valid)")
check(0 [=["match":null]=] clock.vcd ${find} --begin 65 --end 65 --where "stable(valid, 2)")
check(0 [=["match":{"cycle":1,"time":20,]=] fst/basic.fst ${sync} --where "rose(valid) && ready == valid")
foreach(expr "prev()" "prev(valid, 0)" "prev(data, -1)" "prev(valid, 1, 2)" "stable(data)" "stable(data,0)" "rose(data)" "valid != data" "expected == " "data = 0")
    check(1 USAGE_ERROR backpressure.vcd ${sync} --where "${expr}")
endforeach()

# A pulse between equal samples, a redundant assignment and multiple updates at one tick.
set(window context --clock clk --cycle 1 --around-cycles 0 --timeline req ack)
check(0 [=["rows":[[1,17,"0","1"]]]=] timeline.vcd ${window})
check(0 [=["events":[{"time":7,"delta_ticks":-10,"sample_cycle":1,"delta_cycles":0,"changes":[{"path":"tb.req","from":"0","to":"1"}]},{"time":9,"delta_ticks":-8,"sample_cycle":1,"delta_cycles":0,"changes":[{"path":"tb.req","from":"1","to":"0"}]},{"time":13,"delta_ticks":-4,"sample_cycle":1,"delta_cycles":0,"changes":[{"path":"tb.req","from":"0","to":"x"},{"path":"tb.req","from":"x","to":"z"},{"path":"tb.ack","from":"0","to":"1"}]},{"time":17,"delta_ticks":0,"sample_cycle":1,"delta_cycles":0,"changes":[{"path":"tb.req","from":"z","to":"0"}]}]]=]
    timeline.vcd ${window})
check(0 [=[{"path":"tb.ack","from":"0","to":"1"}]}]}}]=] timeline.vcd ${window} --phase before)
check(0 [=["time":17,"delta_ticks":-18446744073709551598,"sample_cycle":2,"delta_cycles":0]=]
    timeline.vcd context --clock clk --cycle 2 --phase before --around-cycles 0 --timeline req)
check(0 [=["time":18446744073709551615,"delta_ticks":18446744073709551598,"sample_cycle":3,"delta_cycles":1]=]
    timeline.vcd context --clock clk --cycle 2 --cycle-base 1 --timeline ack)
check(0 [=["events":[{"time":13,]=] timeline.vcd find --clock clk --where "ack" --begin 13ns --end 17ns --timeline req)
check(0 [=["timeline":null]=] timeline.vcd find --clock clk --where "req" --timeline)
check(0 [=["timeline":{"anchor_cycle":1,"anchor_time":20,"events":[]}]=] backpressure.vcd
    context --clock clk --cycle 1 --after-reset rst_n --edge falling --timeline valid --around-cycles 0)
check(0 [=["anchor_cycle":7,"anchor_time":85,"events":[{"time":85,"delta_ticks":0,"sample_cycle":7,"delta_cycles":0,"changes":[{"path":"tb.data","from":"0x5","to":"0000x0z1"}]}]=]
    clock.vcd ${find} --where "valid && !ready" --consecutive 3 --around-cycles 1 data --compact --timeline)
check(0 [=["events":[{"time":15,"delta_ticks":-10,"sample_cycle":0,"delta_cycles":-1,"changes":[{"path":"tb.data","from":null,"to":"0x1"},{"path":"tb.rst_n","from":"0","to":"1"}]}]=]
    clock.vcd context --clock clk --cycle 1 --after-reset rst_n --timeline data --compact)
check(0 [=["time":30,"delta_ticks":-5,"sample_cycle":3,"delta_cycles":0,"changes":[{"path":"tb.data","from":"0x2","to":"0x3"}]]=]
    backpressure.vcd ${sync} --where "prev(valid) && !prev(ready) && changed(data)" --timeline expected)
set(mixed context --clock clk --cycle 1 --timeline valid ready data state)
check(0 [=["path":"tb.data","from":"00000000","to":"00010001"]=] basic.vcd ${mixed})
check(0 "${response}" fst/basic.fst ${mixed})
check(1 USAGE_ERROR basic.vcd ${mixed} --timeline)
check(1 USAGE_ERROR basic.vcd sample clk state --timeline)

# When the sampling clock participates in a predicate it is also an evidence column.
set(clock_operand find --clock clk --edge any --around-cycles 0 --timeline)
check(0 [=["signals":[{"path":"tb.clk","width":1},{"path":"tb.valid","width":1}],"rows":[[1,10,"0","1"]],"row_count":1,"truncated":false,"evidence":[[0,5,"1","0"],[1,10,"0","1"]]]=]
    basic.vcd ${clock_operand} --where "valid == prev(clk)")
check(0 "${response}" fst/basic.fst ${clock_operand} --where "prev(tb.clk) == valid")
check(0 [=["changes":[{"path":"tb.clk","from":"1","to":"0"},{"path":"tb.valid","from":"0","to":"1"}]]=]
    basic.vcd ${clock_operand} --where "valid == prev(tb.clk) && fell(clk)")
check(0 [=["evidence":[[0,5,"0","0"],[1,10,"1","0"]]]=]
    basic.vcd ${clock_operand} --where "prev(clk) == valid" --phase before)
check(0 [=["signals":[{"path":"tb.clk","width":1}],"rows":[[1,10,"0"]]]=]
    basic.vcd ${clock_operand} --where "fell(clk)")
