# Exercise the real entry point without inheriting any deployment configuration.
foreach(variable IN ITEMS BOT_TOKEN BOT_ID TRIAL METRICS SIGNING_KEY CHAT_ID DATABASE PRESET LOCALE MODE
                          RESET OVERLOAD DELIVERY_TIMEOUT OPERATOR_ID MDBX_MAX_MIB)
    unset(ENV{GUARDIAN_${variable}})
endforeach()
execute_process(COMMAND "${GUARDIAN_EXECUTABLE}"
    TIMEOUT 10 RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE diagnostic
    ERROR_STRIP_TRAILING_WHITESPACE)
if(NOT result STREQUAL "2" OR NOT output STREQUAL ""
   OR NOT diagnostic STREQUAL "guardian.configuration_invalid")
    message(FATAL_ERROR "Unexpected guardian startup result: ${result}; process output withheld")
endif()
