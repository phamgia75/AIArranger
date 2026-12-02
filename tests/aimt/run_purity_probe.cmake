# usage: cmake -DSRC=<repo> -DBIN=<scratch> -DINJECT=<kind> -DEXPECT=pass|fail -P run_purity_probe.cmake
# kind source-scan: plants an aimt include under a scratch src/engine and runs zone_a_purity.cmake.
file(REMOVE_RECURSE "${BIN}")
if(INJECT STREQUAL "scan")
    file(WRITE "${BIN}/src/engine/x.cpp" "#include \"aimt/dsp/wav_reader.h\"\n")
    execute_process(COMMAND ${CMAKE_COMMAND} -DSRC=${BIN} -P ${SRC}/tests/aimt/zone_a_purity.cmake
                    RESULT_VARIABLE rc ERROR_VARIABLE out OUTPUT_VARIABLE out2)
else()
    execute_process(COMMAND ${CMAKE_COMMAND} -S ${SRC}/tests/aimt/purity_probe -B ${BIN}
                            -DINJECT=${INJECT} -DPURITY_MODULE=${SRC}/tests/aimt/zone_a_purity_graph.cmake
                    RESULT_VARIABLE rc ERROR_VARIABLE out OUTPUT_VARIABLE out2)
endif()
if(EXPECT STREQUAL "pass" AND NOT rc EQUAL 0)
    message(FATAL_ERROR "probe '${INJECT}' should pass but failed: ${out}")
elseif(EXPECT STREQUAL "fail")
    if(rc EQUAL 0 OR NOT out MATCHES "AIMT_ZONE_A_PURITY")
        message(FATAL_ERROR "probe '${INJECT}' must fail with AIMT_ZONE_A_PURITY (rc=${rc}): ${out}")
    endif()
endif()
