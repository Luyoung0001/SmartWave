set(fixtures "${CMAKE_CURRENT_LIST_DIR}/fixtures")
unset(ENV{SMARTWAVE_CACHE_DIR})

function(compare status expected left right)
    execute_process(COMMAND "${SMARTWAVE}" diff "${fixtures}/${left}" "${fixtures}/${right}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(FIND "${output}" "${expected}" found)
    if(NOT "${result}" STREQUAL "${status}" OR found EQUAL -1)
        message(FATAL_ERROR "diff ${left} ${right} ${ARGN}: expected ${status} and ${expected}, got ${result}: ${output} ${errors}")
    endif()
endfunction()

set(pair reference.vcd backpressure.vcd)
set(aligned --clock clk --after-reset rst_n --signals valid ready data --compact)
compare(0 [=["status":"equal"]=] basic.vcd fst/basic.fst --clock clk --signals valid ready data state --first)
compare(0 [=["compared_cycles":18]=] dialects/iverilog.vcd fst/dialect.fst --clock clk --edge any --signals rst flag state)
compare(0 [=["first_difference":{"cycle":3,"reason":"value","signals":["ready","data"]}]=] ${pair} ${aligned} --first)
compare(0 [=["cycle":3,"left":{"time":95,"values":["1","1","0x2"]},"right":{"time":35,"values":["1","0","0x3"]}]=]
    ${pair} ${aligned} --around-cycles 0)
compare(0 [=["first_difference":{"cycle":4,"reason":"value","signals":["data"]}]=]
    ${pair} ${aligned} --phase before --cycle-base 1)
compare(0 [=["row_count":5]=] ${pair} ${aligned} --around-cycles 2)
compare(0 [=["row_count":7]=] ${pair} ${aligned} --around-cycles 18446744073709551615)
compare(0 [=["row_count":1]=] ${pair} ${aligned} --around-cycles 0)
compare(0 [=["selector":"data","left":"ref.data","right":"tb.data","width":8]=] ${pair} ${aligned})
compare(0 [=["first_difference":{"cycle":0,]=] ${pair} --clock clk --signals valid)
compare(0 [=["cycle":5,"left":{"time":130,"values":["z"]},"right":{"time":55,"values":["x"]}]=]
    ${pair} --clock clk --after-reset rst_n --signals ready --phase before)
compare(0 [=["first_difference":{"cycle":6,"reason":"left_ended","signals":[]}]=]
    ${pair} --clock clk --after-reset rst_n --signals valid --around-cycles 0)
compare(0 [=["first_difference":{"cycle":6,"reason":"right_ended","signals":[]}]=]
    backpressure.vcd reference.vcd --clock clk --after-reset rst_n --signals valid)
compare(0 [=["status":"incomplete"]=] clock.vcd clock.vcd --clock clk --signals data)
compare(0 [=["status":"no_edges"]=] context.vcd context.vcd --clock clk --edge falling --signals a.ready)
compare(0 [=["left":{"time":5,"values":[null]},"right":{"time":5,"values":["00000001"]}]=]
    clock.vcd backpressure.vcd --clock clk --signals data)
compare(1 SIGNAL_AMBIGUOUS basic.vcd context.vcd --clock clk --signals ready)
compare(1 SIGNAL_NOT_FOUND ${pair} --clock clk --signals state)
compare(1 USAGE_ERROR ${pair} --clock clk --signals)
compare(1 USAGE_ERROR ${pair} --clock clk --signals data --begin 1)
compare(1 USAGE_ERROR ${pair} --signals data)
compare(1 USAGE_ERROR ${pair} --clock data --signals valid)
compare(1 USAGE_ERROR ${pair} --clock clk --signals data --phase invalid)
compare(1 USAGE_ERROR real_string.vcd real_string.vcd --clock clk --signals analog_v)
