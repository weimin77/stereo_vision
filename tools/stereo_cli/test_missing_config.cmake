execute_process(
    COMMAND "${CLI}" --demo --resources "${MISSING_DIR}"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)

if(NOT status STREQUAL "2")
    message(FATAL_ERROR "Expected configuration error 2, got ${status}: ${output}${error}")
endif()
if(NOT error MATCHES "config:")
    message(FATAL_ERROR "Expected an explicit configuration error: ${error}")
endif()
