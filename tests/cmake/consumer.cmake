# Build and run tests/cmake/consumer from a clean directory.
function(run)
  execute_process(COMMAND ${ARGV} COMMAND_ERROR_IS_FATAL ANY)
endfunction()

file(REMOVE_RECURSE "${WORK}")
set(args "-DBUILD_SHARED_LIBS=${SHARED}" "-DQUICKWEBP_NO_THREADS=${SERIAL}" -G "${GENERATOR}" "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}"
  "-DCMAKE_C_COMPILER=${COMPILER}" "-DCMAKE_BUILD_TYPE=${CONFIG}"
  "-DCMAKE_C_FLAGS=${FLAGS}")
if(TARGET)
  list(APPEND args "-DCMAKE_C_COMPILER_TARGET=${TARGET}")
endif()
if(SYSTEM)
  list(APPEND args "-DCMAKE_SYSTEM_NAME=${SYSTEM}")
endif()
if(ARCHITECTURES)
  list(APPEND args "-DCMAKE_OSX_ARCHITECTURES=${ARCHITECTURES}")
endif()
if(MODE STREQUAL "package")
  run("${CMAKE_COMMAND}" --install "${BUILD}" --config "${CONFIG}"
    --prefix "${WORK}/staged")
  # The package has to work from any location.
  file(RENAME "${WORK}/staged" "${WORK}/prefix")
  list(APPEND args "-DCMAKE_PREFIX_PATH=${WORK}/prefix"
    "-DEXPECTED_VERSION=${VERSION}")
else()
  list(APPEND args "-DQUICKWEBP_SOURCE=${ROOT}" -DQUICKWEBP_LTO=OFF)
  if(SIMDE)
    list(APPEND args "-DSIMDE_ROOT=${SIMDE}")
  endif()
endif()

run("${CMAKE_COMMAND}" -S "${ROOT}/tests/cmake/consumer" -B "${WORK}/build" ${args})
run("${CMAKE_COMMAND}" --build "${WORK}/build" --config "${CONFIG}" --parallel 2)

file(GLOB_RECURSE program "${WORK}/build/consumer" "${WORK}/build/consumer.exe")
list(LENGTH program count)
if(NOT count EQUAL 1)
  message(FATAL_ERROR "Expected one consumer program, found: ${program}")
endif()
if(program MATCHES "\\.exe$")
  # Windows looks for DLLs next to the program.
  file(GLOB_RECURSE dlls "${WORK}/prefix/*.dll" "${WORK}/build/*.dll")
  get_filename_component(dir "${program}" DIRECTORY)
  foreach(dll IN LISTS dlls)
    file(COPY "${dll}" DESTINATION "${dir}")
  endforeach()
endif()
run(${EMULATOR} "${program}")
