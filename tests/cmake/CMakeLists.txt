# Native checks and tests of the installed CMake package. Run with ctest.
set(_root "${QuickWebP_SOURCE_DIR}")

function(_quickwebp_test name)
  add_test(NAME ${name} COMMAND ${name})
  # Wait at most ten minutes, also under CPU emulation.
  set_tests_properties(${name} PROPERTIES TIMEOUT 600)
endfunction()

# Public API tests use the same definitions as downstream consumers.
function(_quickwebp_public name source)
  add_executable(${name} "${_root}/tests/${source}")
  target_link_libraries(${name} PRIVATE quickwebp_flags QuickWebP::quickwebp)
  target_compile_options(${name} PRIVATE -UNDEBUG)
  _quickwebp_test(${name})
endfunction()

_quickwebp_public(embedding native/embedding.c)
if(NOT QUICKWEBP_NO_DECODE AND NOT QUICKWEBP_NO_LOSSY)
  _quickwebp_public(cutouts native/cutouts.c)
endif()
if(NOT QUICKWEBP_NO_DECODE AND NOT QUICKWEBP_NO_LOSSY AND NOT QUICKWEBP_NO_LOSSLESS)
  _quickwebp_public(boundaries native/boundaries.c)
  _quickwebp_public(codec_api native/codec_api.c)
  _quickwebp_public(roundtrip properties/roundtrip.c)
  if(QUICKWEBP_BUILD_SPRITES)
    _quickwebp_public(check-link check_link.c)
    target_link_libraries(check-link PRIVATE QuickWebP::quicksprites)
  endif()
endif()

# Direct unit tests use the native single-ISA kernels. The public tests above
# exercise the CPU dispatch and the actual library that will be installed.
function(_quickwebp_stage name)
  add_executable(${name} "${_root}/tests/native/${name}.c" ${ARGN} ${_codec_platform})
  target_link_libraries(${name} PRIVATE quickwebp_codec_flags)
  target_compile_options(${name} PRIVATE -UNDEBUG)
  _quickwebp_test(${name})
endfunction()
set(_mem "${_root}/src/core/mem.c")
if(NOT QUICKWEBP_NO_LOSSY)
  _quickwebp_stage(analyze "${_root}/src/vp8/analyze.c" ${_mem})
  _quickwebp_stage(convert)
  _quickwebp_stage(vp8_writer)
  _quickwebp_stage(vp8_symbols)
  if(NOT QUICKWEBP_NO_DECODE)
    _quickwebp_stage(limits "${_root}/src/vp8/analyze.c" "${_root}/src/vp8/convert.c"
      "${_root}/src/vp8/read.c" "${_root}/src/core/frame.c" ${_mem})
    _quickwebp_stage(gradient)
    _quickwebp_stage(opacity "${_root}/src/vp8/opacity.c" ${_mem})
    _quickwebp_stage(vp8_read ${_mem})
  endif()
endif()
if(NOT QUICKWEBP_NO_LOSSLESS AND NOT QUICKWEBP_NO_DECODE)
  _quickwebp_stage(vp8l_read "${_root}/src/vp8l/read.c" ${_mem})
  _quickwebp_stage(vp8l_write "${_root}/src/vp8l/write.c" "${_root}/src/vp8l/read.c" ${_mem})
endif()
if(QUICKWEBP_BUILD_SPRITES)
  add_executable(sprite_checks "${_root}/tests/native/sprite_checks.c"
    ${_sprite_sources} ${_sprite_platform})
  target_compile_definitions(sprite_checks PRIVATE QS_RAW_TEST QS_BUILD)
  target_compile_options(sprite_checks PRIVATE -UNDEBUG)
  target_include_directories(sprite_checks PRIVATE "${_root}/include/quickwebp" "${_root}/src/sprites")
  target_link_libraries(sprite_checks PRIVATE quickwebp_flags)
  _quickwebp_test(sprite_checks)
endif()
if(NOT QUICKWEBP_NO_THREADS AND NOT APPLE)
  add_executable(threads threads.c ${_codec_platform})
  target_link_libraries(threads PRIVATE quickwebp_codec_flags)
  target_compile_options(threads PRIVATE -UNDEBUG)
  target_compile_definitions(threads PRIVATE QUICK_POOL_WORKERS=7)
  _quickwebp_test(threads)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  if(_family STREQUAL "arm")
    add_executable(dot dot.c)
    target_link_libraries(dot PRIVATE quickwebp_codec_flags)
    target_compile_options(dot PRIVATE -UNDEBUG)
    _quickwebp_test(dot)
  endif()
  if(BUILD_SHARED_LIBS AND NOT QUICKWEBP_NO_DECODE AND NOT QUICKWEBP_NO_LOSSY)
    add_executable(unload unload.c)
    target_link_libraries(unload PRIVATE quickwebp_flags ${CMAKE_DL_LIBS})
    target_compile_options(unload PRIVATE -UNDEBUG)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
      target_compile_options(unload PRIVATE -fno-sanitize=function)
    endif()
    add_test(NAME unload COMMAND unload $<TARGET_FILE:quickwebp>)
  endif()
endif()

if(NOT QUICKWEBP_BUILD_SPRITES OR QUICKWEBP_NO_LOSSLESS OR QUICKWEBP_NO_LOSSY)
  return()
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
