# Runs an image and checks its exit code. Any other way of ending fails.
execute_process(COMMAND ${COMMAND} run --max-cycles 1000000000 --stats ${OPTIONS} ${ELF}
  RESULT_VARIABLE result)
if(NOT result EQUAL EXPECTED)
  message(FATAL_ERROR "exit code ${result}, expected ${EXPECTED}")
endif()
