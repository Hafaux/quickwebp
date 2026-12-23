execute_process(COMMAND "${PYTHON}" -B "${ROOT}/lossy/sources.py" ${ARCH}
  OUTPUT_VARIABLE expected OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "\n" ";" expected "${expected}")
file(STRINGS "${LIST}" actual)
list(TRANSFORM actual REPLACE "^${ROOT}/" "")
list(SORT expected)
list(SORT actual)
if(NOT actual STREQUAL expected)
  message(FATAL_ERROR "CMake:\n${actual}\n\nlossy/sources.py:\n${expected}")
endif()
list(LENGTH actual count)
message(STATUS "Verified ${count} lossy sources")
