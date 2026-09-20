execute_process(COMMAND "${EXAMPLE}" RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT result STREQUAL "0" OR NOT output MATCHES "Hello from libdos")
    message(FATAL_ERROR "Embedding example did not exit successfully and print its greeting (${result}):\n${output}${errors}")
endif()
