# Runs COMMAND (a list) and fails unless its exit code is EXPECTED.
execute_process(COMMAND ${COMMAND} RESULT_VARIABLE code ERROR_VARIABLE messages)
if (NOT code EQUAL EXPECTED)
  message(FATAL_ERROR "exit code ${code}, expected ${EXPECTED}: ${messages}")
endif ()
