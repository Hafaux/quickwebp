# Native checks and tests of the installed CMake package. Run with ctest.
set(_root "${QuickWebP_SOURCE_DIR}")

function(_quickwebp_test name)
  add_test(NAME ${name} COMMAND ${name})
  # Wait at most ten minutes, also under CPU emulation.
  set_tests_properties(${name} PROPERTIES TIMEOUT 600)
endfunction()

# Public headers and exported functions only.
add_executable(check-link "${_root}/tests/check_link.c")
add_executable(boundaries "${_root}/tests/native/boundaries.c")
target_link_libraries(check-link PRIVATE QuickWebP::quickwebp QuickWebP::quicksprites)
target_link_libraries(boundaries PRIVATE quickwebp_flags QuickWebP::quickwebp)
# These tests report failures with assert.
target_compile_options(boundaries PRIVATE -UNDEBUG)
_quickwebp_test(check-link)
_quickwebp_test(boundaries)
add_executable(codec_api "${_root}/tests/native/codec_api.c")
target_link_libraries(codec_api PRIVATE quickwebp_flags QuickWebP::quickwebp)
target_compile_options(codec_api PRIVATE -UNDEBUG)
_quickwebp_test(codec_api)
add_executable(roundtrip "${_root}/tests/properties/roundtrip.c")
target_link_libraries(roundtrip PRIVATE quickwebp_flags QuickWebP::quickwebp)
target_compile_options(roundtrip PRIVATE -UNDEBUG)
_quickwebp_test(roundtrip)

# Internal stages, compiled from the sources with the flags of the codec.
function(_quickwebp_stage name)
  add_executable(${name} "${_root}/tests/native/${name}.c" ${ARGN} ${_codec_platform})
  target_link_libraries(${name} PRIVATE quickwebp_codec_flags)
  target_compile_options(${name} PRIVATE -UNDEBUG -ffunction-sections -fdata-sections)
  # The stages include files with references to parts they do not call.
  if(APPLE)
    target_link_options(${name} PRIVATE LINKER:-dead_strip)
  else()
    target_link_options(${name} PRIVATE ${_lto} LINKER:--gc-sections)
  endif()
  _quickwebp_test(${name})
endfunction()
_quickwebp_stage(masks)
# Source options follow -Wall on the command line.
set_property(SOURCE "${_root}/tests/native/masks.c" PROPERTY
  COMPILE_OPTIONS -Wno-unused-function)
_quickwebp_stage(boolean)
_quickwebp_stage(gradient)
_quickwebp_stage(rgba_vp8)
# PE linkers resolve every reference before they discard unused functions.
if(NOT WIN32)
  _quickwebp_stage(coefficients)
  _quickwebp_stage(import_vp8
    "${_root}/third_party/libwebp/src/dsp/cpu.c"
    "${_root}/third_party/libwebp/src/enc/picture_tools_enc.c")
endif()

add_executable(sprite_checks "${_root}/tests/native/sprite_checks.c"
  ${_sprite_sources} ${_sprite_platform})
target_compile_definitions(sprite_checks PRIVATE QS_RAW_TEST QS_BUILD)
target_compile_options(sprite_checks PRIVATE -UNDEBUG -ffp-contract=off)
target_include_directories(sprite_checks PRIVATE "${_root}/native" "${_root}/sprites")
target_link_libraries(sprite_checks PRIVATE quickwebp_flags)
_quickwebp_test(sprite_checks)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(threads threads.c ${_codec_platform})
  target_link_libraries(threads PRIVATE quickwebp_codec_flags)
  target_compile_options(threads PRIVATE -UNDEBUG)
  target_compile_definitions(threads PRIVATE QUICK_POOL_WORKERS=7)
  _quickwebp_test(threads)
  if(_family STREQUAL "arm")
    add_executable(dot dot.c)
    target_link_libraries(dot PRIVATE quickwebp_codec_flags)
    target_compile_options(dot PRIVATE -UNDEBUG -Wno-builtin-macro-redefined)
    _quickwebp_test(dot)
  endif()
  add_executable(unload unload.c)
  target_link_libraries(unload PRIVATE quickwebp_flags ${CMAKE_DL_LIBS})
  # The test has no header for the bridge, so its pointers use void.
  target_compile_options(unload PRIVATE -UNDEBUG -fno-sanitize=function)
  add_test(NAME unload COMMAND unload $<TARGET_FILE:quickwebp>)
endif()

# The CMake source list has to agree with the list of the shell builds.
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  list(JOIN _lossy_sources "\n" _text)
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sources.txt"
    CONTENT "${_text}\n" @ONLY)
  if(_family STREQUAL "arm")
    set(_arch arm64)
  else()
    set(_arch avx2)
  endif()
  add_test(NAME sources COMMAND ${CMAKE_COMMAND}
    -DPYTHON=${Python3_EXECUTABLE} -DROOT=${_root} -DARCH=${_arch}
    -DLIST=${CMAKE_CURRENT_BINARY_DIR}/sources.txt
    -P "${CMAKE_CURRENT_SOURCE_DIR}/sources.cmake")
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
    -DVERSION=${PROJECT_VERSION}
    -DGENERATOR=${CMAKE_GENERATOR}
    -DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
    -DCOMPILER=${CMAKE_C_COMPILER}
    -DTARGET=${CMAKE_C_COMPILER_TARGET}
    "-DFLAGS=${CMAKE_C_FLAGS}"
    -DSYSTEM=$<$<BOOL:${CMAKE_CROSSCOMPILING}>:${CMAKE_SYSTEM_NAME}>
    -DARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}
    -DSIMDE=${QUICKWEBP_SIMDE_DIR}
    "-DEMULATOR=${CMAKE_CROSSCOMPILING_EMULATOR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/consumer.cmake")
  set_tests_properties(consumer-${_mode} PROPERTIES TIMEOUT 1200)
endforeach()
