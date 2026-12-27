# Two processes first observe the same empty catalog. Exactly one may publish it.
string(RANDOM LENGTH 16 label)
set(store "${CMAKE_CURRENT_BINARY_DIR}/imtg-init-${label}")
execute_process(COMMAND "${PROBE}" .a "${store}"
                COMMAND "${PROBE}" .b "${store}"
                RESULTS_VARIABLE results TIMEOUT 60)
if(NOT "${results}" STREQUAL "0;0")
    message(FATAL_ERROR "Concurrent MDBX setup failed: ${results}")
endif()
file(READ "${store}.a.result" first)
file(READ "${store}.b.result" second)
if(NOT "${first}${second}" MATCHES "^(01|10)$")
    message(FATAL_ERROR "Expected one creator and one strict reopen: ${first},${second}")
endif()

function(check_exit phase expected)
    execute_process(COMMAND "${PROBE}" "${phase}" "${store}" RESULT_VARIABLE actual TIMEOUT 30)
    if(NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "${phase}: expected exit ${expected}, got ${actual}")
    endif()
endfunction()

check_exit(read-only 0)
check_exit(before 83)
check_exit(after 84)
check_exit(verify 0)
file(REMOVE "${store}" "${store}-lck" "${store}.a" "${store}.b"
    "${store}.a.result" "${store}.b.result" "${store}.ready" "${store}.checked")
