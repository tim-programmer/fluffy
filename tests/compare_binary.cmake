# Runs an image that writes binary results to standard output, and checks that they are
# the bytes in EXPECTED_FILE.
execute_process(COMMAND ${COMMAND} ${ELF} OUTPUT_FILE ${OUTPUT} RESULT_VARIABLE result)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "exit code ${result}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files ${OUTPUT} ${EXPECTED_FILE}
  RESULT_VARIABLE different)
if(different)
  message(FATAL_ERROR "${OUTPUT} differs from ${EXPECTED_FILE}")
endif()
