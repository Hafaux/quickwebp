# Native checks and tests of the installed CMake package. Run with ctest.
set(_root "${QuickWebP_SOURCE_DIR}")
if(NOT QUICKWEBP_CORE_ONLY)
  add_subdirectory(libwebp)
endif()

function(_quickwebp_test name)
  add_test(NAME ${name} COMMAND ${name})
  # Wait at most ten minutes, also under CPU emulation.
  set_tests_properties(${name} PROPERTIES TIMEOUT 600)
endfunction()

# Public API tests use the same definitions as downstream consumers.
function(_quickwebp_public name)
  add_executable(${name} "${_root}/tests/native/${name}.c")
  target_link_libraries(${name} PRIVATE quickwebp_flags ${_library})
  target_compile_options(${name} PRIVATE -UNDEBUG)
  _quickwebp_test(${name})
endfunction()

_quickwebp_public(embedding)
if(NOT QUICKWEBP_NO_DECODE AND NOT QUICKWEBP_NO_LOSSY AND NOT QUICKWEBP_NO_LOSSLESS)
  _quickwebp_public(boundaries)
  _quickwebp_public(codec_api)
  _quickwebp_public(animation)
  _quickwebp_public(roundtrip)
endif()

# Direct unit tests use the native single-ISA kernels. The public tests above
# exercise the CPU dispatch and the actual library that will be installed.
function(_quickwebp_stage name)
  add_executable(${name} "${_root}/tests/native/${name}.c" ${ARGN} ${_codec_platform})
  target_link_libraries(${name} PRIVATE quickwebp_codec_flags)
  target_compile_options(${name} PRIVATE -UNDEBUG)
  _quickwebp_test(${name})
endfunction()

# A separate baseline entry point checks CPU and OS support before any
# instructions in the specialized test body can execute.
function(_quickwebp_x86_test name tier flag level)
  set(test "${name}_${tier}")
  add_library(${test}_body OBJECT native/${name}.c)
  set_target_properties(${test}_body PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
  target_link_libraries(${test}_body PRIVATE quickwebp_codec_flags)
  target_compile_definitions(${test}_body PRIVATE main=qw_test_body)
  target_compile_options(${test}_body PRIVATE -UNDEBUG ${_clang_option}${flag})
  add_executable(${test} native/check_isa.c ${_codec_platform})
  target_compile_definitions(${test} PRIVATE QW_TEST_LEVEL=${level})
  target_link_libraries(${test} PRIVATE quickwebp_codec_flags ${test}_body)
  _quickwebp_test(${test})
  set_tests_properties(${test} PROPERTIES SKIP_RETURN_CODE 77)
endfunction()

set(_mem "${_root}/src/core/workspace.c")
_quickwebp_stage(workspace ${_mem})
if(NOT QUICKWEBP_NO_LOSSY)
  _quickwebp_stage(analyze "${_root}/src/vp8/analyze.c" ${_mem})
  _quickwebp_stage(convert)
  _quickwebp_stage(vp8_kernels)
  if(QUICKWEBP_X86_DISPATCH AND NOT QUICKWEBP_SIMDE_PORTABLE)
    foreach(test convert vp8_kernels)
      _quickwebp_x86_test(${test} sse41 -msse4.1 1)
      _quickwebp_x86_test(${test} avx2 -mavx2 2)
    endforeach()
  endif()
  if(NOT QUICKWEBP_NO_DECODE)
    _quickwebp_stage(limits "${_root}/src/vp8/analyze.c" "${_root}/src/vp8/convert.c"
      "${_root}/src/vp8/read.c" "${_root}/src/core/frame.c" ${_mem})
    _quickwebp_stage(opacity "${_root}/src/vp8/opacity.c" ${_mem})
    _quickwebp_stage(vp8_read ${_mem})
  endif()
endif()
if(NOT QUICKWEBP_NO_LOSSLESS AND QUICKWEBP_TARGET_X64 AND NOT QUICKWEBP_SIMDE_PORTABLE)
  if(QUICKWEBP_X86_DISPATCH)
    _quickwebp_x86_test(predictor_modes avx2 -mavx2 2)
  else()
    _quickwebp_stage(predictor_modes)
    set_tests_properties(predictor_modes PROPERTIES SKIP_RETURN_CODE 77)
  endif()
endif()
if(NOT QUICKWEBP_NO_LOSSLESS AND NOT QUICKWEBP_NO_DECODE)
  _quickwebp_stage(vp8l_read "${_root}/src/vp8l/read.c" ${_mem})
  _quickwebp_stage(vp8l_write "${_root}/src/vp8l/write.c" "${_root}/src/vp8l/read.c" ${_mem})
endif()
# Every header has to compile alone, without help from what is included before it.
if(NOT QUICKWEBP_NO_LOSSY AND NOT QUICKWEBP_NO_LOSSLESS AND NOT QUICKWEBP_NO_DECODE)
  file(GLOB _headers RELATIVE "${_root}/src" CONFIGURE_DEPENDS "${_root}/src/*/*.h")
  if(QUICKWEBP_CORE_ONLY)
    list(FILTER _headers EXCLUDE REGEX "^libwebp/")
  endif()
  set(_units)
  foreach(_header IN LISTS _headers)
    string(REPLACE "/" "_" _unit "headers/${_header}.c")
    file(CONFIGURE OUTPUT "${_unit}" @ONLY CONTENT
      "#pragma GCC diagnostic ignored \"-Wunused-function\"\n#include \"@_header@\"\n")
    list(APPEND _units "${CMAKE_CURRENT_BINARY_DIR}/${_unit}")
  endforeach()
  add_library(headers OBJECT ${_units})
  target_link_libraries(headers PRIVATE quickwebp_codec_flags)
  target_include_directories(headers PRIVATE "${_root}/src/libwebp")
endif()

if(NOT QUICKWEBP_NO_THREADS AND NOT APPLE)
  add_executable(threads native/threads.c ${_codec_platform})
  target_link_libraries(threads PRIVATE quickwebp_codec_flags)
  target_compile_options(threads PRIVATE -UNDEBUG)
  target_compile_definitions(threads PRIVATE QUICK_POOL_WORKERS=7)
  _quickwebp_test(threads)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  if(_family STREQUAL "arm")
    add_executable(dot native/dot.c)
    target_link_libraries(dot PRIVATE quickwebp_codec_flags)
    target_compile_options(dot PRIVATE -UNDEBUG)
    _quickwebp_test(dot)
  endif()
  if(BUILD_SHARED_LIBS AND NOT QUICKWEBP_NO_DECODE AND NOT QUICKWEBP_NO_LOSSY)
    add_executable(unload native/unload.c)
    target_link_libraries(unload PRIVATE quickwebp_codec_flags ${CMAKE_DL_LIBS})
    target_compile_options(unload PRIVATE -UNDEBUG)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
      target_compile_options(unload PRIVATE -fno-sanitize=function)
    endif()
    add_test(NAME unload COMMAND unload $<TARGET_FILE:${_library}>)
  endif()
endif()

if(QUICKWEBP_CORE_ONLY)
  return()
endif()

# Damaged files for all decoders, including the libwebp interface.
foreach(_name invalid malformed)
  _quickwebp_public(${_name})
  target_sources(${_name} PRIVATE "${_root}/tests/fuzz/decode.c")
  target_link_libraries(${_name} PRIVATE $<$<BOOL:${UNIX}>:m>)
endforeach()
target_sources(malformed PRIVATE "${_root}/tests/fuzz/options.c")
file(GLOB _fuzz_corpus RELATIVE "${_root}" CONFIGURE_DEPENDS
  "${_root}/tests/fuzz/corpus/*.webp")
list(SORT _fuzz_corpus)
set(_fuzz_corpus_paths)
foreach(_seed IN LISTS _fuzz_corpus)
  list(APPEND _fuzz_corpus_paths "${_root}/${_seed}")
endforeach()
add_test(NAME fuzz_corpus COMMAND malformed --corpus ${_fuzz_corpus_paths})
set_tests_properties(fuzz_corpus PROPERTIES TIMEOUT 600)
if(QUICKWEBP_FUZZ)
  add_executable(fuzz_animation "${_root}/tests/fuzz/animation.c")
  target_link_libraries(fuzz_animation PRIVATE quickwebp_flags webpmux webpdemux)
  target_compile_options(fuzz_animation PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_animation PRIVATE -fsanitize=fuzzer)
  add_executable(fuzz_decode "${_root}/tests/fuzz/decode.c")
  target_link_libraries(fuzz_decode PRIVATE quickwebp_flags ${_library})
  target_compile_options(fuzz_decode PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_decode PRIVATE -fsanitize=fuzzer)
  add_executable(fuzz_options "${_root}/tests/fuzz/options.c")
  target_link_libraries(fuzz_options PRIVATE quickwebp_flags ${_library})
  target_compile_definitions(fuzz_options PRIVATE QUICKWEBP_FUZZ_ENTRY)
  target_compile_options(fuzz_options PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_options PRIVATE -fsanitize=fuzzer)
  add_executable(fuzz_roundtrip native/roundtrip.c)
  target_link_libraries(fuzz_roundtrip PRIVATE quickwebp_flags ${_library})
  target_compile_definitions(fuzz_roundtrip PRIVATE QUICKWEBP_FUZZ_ENTRY)
  target_compile_options(fuzz_roundtrip PRIVATE -UNDEBUG -fsanitize=fuzzer)
  target_link_options(fuzz_roundtrip PRIVATE -fsanitize=fuzzer)
endif()

# Install to a temporary prefix, move it, then build a separate project with
# find_package. Build the same project once more with add_subdirectory.
foreach(_mode package subdirectory)
  if(_mode STREQUAL "package" AND NOT QUICKWEBP_INSTALL)
    continue()
  endif()
  add_test(NAME consumer-${_mode} COMMAND ${CMAKE_COMMAND}
    -DMODE=${_mode}
    -DROOT=${_root}
    -DBUILD=${QuickWebP_BINARY_DIR}
    -DWORK=${CMAKE_CURRENT_BINARY_DIR}/${_mode}
    -DCONFIG=$<CONFIG>
    -DSHARED=${BUILD_SHARED_LIBS} -DSERIAL=${QUICKWEBP_NO_THREADS}
    -DGENERATOR=${CMAKE_GENERATOR}
    -DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
    -DCOMPILER=${CMAKE_C_COMPILER}
    -DTARGET=${CMAKE_C_COMPILER_TARGET}
    "-DFLAGS=${CMAKE_C_FLAGS}"
    -DSYSTEM=$<$<BOOL:${CMAKE_CROSSCOMPILING}>:${CMAKE_SYSTEM_NAME}>
    -DARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}
    -DSIMDE=${QUICKWEBP_SIMDE_DIR}
    "-DEMULATOR=${CMAKE_CROSSCOMPILING_EMULATOR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/consumer/run.cmake")
  set_tests_properties(consumer-${_mode} PROPERTIES TIMEOUT 1200)
endforeach()
