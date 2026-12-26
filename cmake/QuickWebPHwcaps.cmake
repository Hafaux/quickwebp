# glibc 2.33 and later load the best variant for linked applications.
if(NOT _family STREQUAL "x86" OR APPLE OR WIN32 OR NOT BUILD_SHARED_LIBS)
  message(FATAL_ERROR "QUICKWEBP_X86_HWCAPS needs an x86-64 Linux target")
endif()
if(QUICKWEBP_CPU)
  message(FATAL_ERROR "QUICKWEBP_X86_HWCAPS needs the baseline QUICKWEBP_CPU")
endif()
get_target_property(_base_dir ${_library} LIBRARY_OUTPUT_DIRECTORY)
if(NOT _base_dir)
  set(_base_dir "${QuickWebP_BINARY_DIR}/lib")
endif()
foreach(_variant "x86-64-v2 ssse3" "x86-64-v3 avx2")
  separate_arguments(_variant)
  list(GET _variant 0 _level)
  list(GET _variant 1 _isa)
  set(_target quickwebp_${_isa})
  _quickwebp_add_codec(${_target})
  # Only the instructions checked by _qw_cpu, not the whole level.
  target_compile_options(${_target} PRIVATE -m${_isa})
  set_target_properties(${_target} PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${_base_dir}/glibc-hwcaps/${_level}")
  if(QUICKWEBP_INSTALL)
    install(TARGETS ${_target} LIBRARY
      DESTINATION "${CMAKE_INSTALL_LIBDIR}/glibc-hwcaps/${_level}"
      COMPONENT runtime NAMELINK_COMPONENT development)
  endif()
endforeach()
# The same probe as the Windows package, for loaders that use full paths.
add_library(quickwebp_cpu MODULE "${QuickWebP_SOURCE_DIR}/src/platform/x86/probe.c")
target_compile_options(quickwebp_cpu PRIVATE -march=x86-64)
set_target_properties(quickwebp_cpu PROPERTIES PREFIX "" OUTPUT_NAME _qw_cpu)
