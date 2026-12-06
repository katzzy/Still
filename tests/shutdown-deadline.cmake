execute_process(COMMAND "${PROBE}" --shutdown-timeout TIMEOUT 12 RESULT_VARIABLE actual)
if(NOT actual STREQUAL "1460")
  message(FATAL_ERROR "Stalled ConPTY shutdown: expected ERROR_TIMEOUT (1460), got ${actual}")
endif()
