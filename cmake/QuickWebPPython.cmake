# The accelerator uses CPython's stable ABI. The Python modules work without it.
# AUTO skips cross-builds, which would find the Python headers of the host.
if(QUICKWEBP_PYTHON_ACCELERATOR STREQUAL "AUTO" AND
    (CMAKE_CROSSCOMPILING OR NOT PROJECT_IS_TOP_LEVEL))
  set(_accelerator OFF)
else()
  set(_accelerator ${QUICKWEBP_PYTHON_ACCELERATOR})
endif()
if((_accelerator OR _accelerator STREQUAL "AUTO") AND NOT WIN32)
  find_package(Python3 3.10 QUIET COMPONENTS Interpreter Development.Module)
  set(_no_gil "")
  if(Python3_FOUND AND NOT CMAKE_CROSSCOMPILING)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c
      "import sys, sysconfig; print(int(sys.implementation.name != 'cpython' or bool(sysconfig.get_config_var('Py_GIL_DISABLED'))))"
      OUTPUT_VARIABLE _no_gil OUTPUT_STRIP_TRAILING_WHITESPACE)
  endif()
  if(Python3_FOUND AND NOT _no_gil STREQUAL "1")
    add_library(quickwebp_collect MODULE
      "${QuickWebP_SOURCE_DIR}/bindings/python/collect.c")
    target_link_libraries(quickwebp_collect PRIVATE quickwebp_flags quicksprites)
    target_include_directories(quickwebp_collect PRIVATE "${QuickWebP_SOURCE_DIR}/src/sprites")
    target_include_directories(quickwebp_collect SYSTEM PRIVATE
      ${Python3_INCLUDE_DIRS})
    if(APPLE)
      target_link_options(quickwebp_collect PRIVATE LINKER:-undefined,dynamic_lookup)
      set(_origin "@loader_path")
    else()
      set(_origin "$ORIGIN")
    endif()
    set_target_properties(quickwebp_collect PROPERTIES
      PREFIX "" SUFFIX ".so" OUTPUT_NAME _qs_collect.abi3
      C_VISIBILITY_PRESET hidden C_EXTENSIONS OFF
      BUILD_RPATH "${_origin}" INSTALL_RPATH "${_origin}")
    message(STATUS "QuickWebP: Python accelerator with ${Python3_INCLUDE_DIRS}")
  elseif(_accelerator STREQUAL "AUTO")
    message(STATUS "QuickWebP: building without the optional Python accelerator")
  else()
    message(FATAL_ERROR "The Python accelerator needs headers for a standard "
      "CPython 3.10 or later. Set Python3_ROOT_DIR or Python3_EXECUTABLE.")
  endif()
elseif(WIN32 AND _accelerator AND NOT _accelerator STREQUAL "AUTO")
  message(FATAL_ERROR "Use packaging/windows/build.py for the Windows accelerator")
endif()
