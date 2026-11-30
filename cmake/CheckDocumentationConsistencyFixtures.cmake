if(NOT DEFINED IMTG_SOURCE_DIR OR NOT DEFINED IMTG_BINARY_DIR)
    message(FATAL_ERROR "IMTG_SOURCE_DIR and IMTG_BINARY_DIR are required")
endif()
file(READ "${IMTG_SOURCE_DIR}/docs/IMPLEMENTATION_STATUS.md" original)
set(fixture_dir "${IMTG_BINARY_DIR}/documentation-fixtures")
file(MAKE_DIRECTORY "${fixture_dir}")
string(REPLACE "not merged into the current `main`" "merged `main`" contradictory "${original}")
file(WRITE "${fixture_dir}/contradictory.md" "${contradictory}")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DIMTG_SOURCE_DIR=${IMTG_SOURCE_DIR}"
    "-DIMTG_STATUS_FILE=${fixture_dir}/contradictory.md"
    -P "${IMTG_SOURCE_DIR}/cmake/CheckDocumentationConsistency.cmake"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(result EQUAL 0)
    message(FATAL_ERROR "The contradictory status fixture was not rejected: ${output}${error}")
endif()
message(STATUS "Contradictory merged-main status is rejected")
