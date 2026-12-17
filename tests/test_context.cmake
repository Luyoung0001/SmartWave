function(check_context status fixture expected)
    execute_process(
        COMMAND "${SMARTWAVE}" "${CMAKE_CURRENT_LIST_DIR}/fixtures/${fixture}" context ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    string(FIND "${output}" "${expected}" found)
    if(NOT "${result}" STREQUAL "${status}" OR found EQUAL -1)
        message(FATAL_ERROR "${fixture} context ${ARGN} expected exit ${status} and ${expected}, got ${result}: ${output} ${errors}")
    endif()
    set(response "${output}" PARENT_SCOPE)
endfunction()

check_context(0 basic.vcd
    [=["time":20,"signals":[{"path":"tb.state","width":4,"event_time":20,"value_text":"0011","value_int":3,"has_unknown":false,"before":[[10,"0101"]],"after":[[25,"0101"]],"omitted_before":1,"omitted_after":0},{"path":"tb.ready"]=]
    20 state tb.ready)
set(vcd "${response}")
check_context(0 fst/basic.fst [=["path":"tb.ready"]=] 20 tb.state ready state)
if(NOT response STREQUAL vcd)
    message(FATAL_ERROR "FST and VCD disagree: ${response} vs ${vcd}")
endif()

check_context(0 context.vcd [=["event_time":null,"value_text":null,"value_int":null,"has_unknown":true,"before":[],"after":[[5,"x"]]=] 0 a.ready)
check_context(0 context.vcd [=["event_time":10,"value_text":"1","value_int":1,"has_unknown":false,"before":[[5,"x"],[10,"0"]],"after":[[15,"z"]]=] 10 a.ready --around 2)
check_context(0 context.vcd [=["event_time":15,"value_text":"z","value_int":null,"has_unknown":true,"before":[],"after":[],"omitted_before":3]=] 20 tb.a.ready --around 0)
check_context(0 context.vcd [=["path":"tb.clk","width":1,"event_time":5,"value_text":"1"]=] 20 clk clock_alias)
check_context(0 fst/basic.fst [=["end_time":30,"time":30]=] 30 clk)
check_context(0 dialects/verilator.vcd [=["path":"TOP.dialect_tb.u_inner.counter"]=] 4000 u_inner.counter)
check_context(0 fst/dialect.fst [=["value_text":"xxxx","value_int":null,"has_unknown":true]=] 0 flag)

check_context(1 context.vcd [=["code":"SIGNAL_AMBIGUOUS"]=] 5 clk ready)
check_context(1 context.vcd "tb.a.ready, tb.b.ready" 5 ready)
check_context(1 fst/basic.fst [=["code":"SIGNAL_NOT_FOUND"]=] 20 state lid)
check_context(1 basic.vcd "possible paths: tb.valid" 20 wrong.valid)
check_context(1 basic.vcd "outside the trace" 31 state)
check_context(1 basic.vcd [=["code":"USAGE_ERROR"]=] 20 --around 1)
check_context(1 basic.vcd [=["code":"USAGE_ERROR"]=] 20 state --around -1)
check_context(1 basic.vcd [=["code":"USAGE_ERROR"]=] 18446744073709551616 state)
