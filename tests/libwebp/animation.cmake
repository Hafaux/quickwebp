cmake_minimum_required(VERSION 3.21)
# Exchange bitstreams between two processes with independent library paths.
foreach(mode RANGE 0 5)
  foreach(writer own ref)
    if(mode EQUAL 5 AND writer STREQUAL "ref")
      continue()
    endif()
    set(file "${writer}-${mode}.webp")
    execute_process(COMMAND "${${writer}}" ${mode} write "${file}" COMMAND_ERROR_IS_FATAL ANY)
    foreach(reader own ref)
      execute_process(COMMAND "${${reader}}" ${mode} "${file}" "${file}.${reader}"
        COMMAND_ERROR_IS_FATAL ANY)
    endforeach()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${file}.own" "${file}.ref"
      COMMAND_ERROR_IS_FATAL ANY)
  endforeach()
endforeach()
