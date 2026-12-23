# A replacement for the libwebp library, built on QuickWebP.
cmake_minimum_required(VERSION 3.21...4.0)
project(QuickWebPCompat VERSION 1.6.0 LANGUAGES C
  DESCRIPTION "libwebp 1.6 C interface for QuickWebP")

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(WEBP_COMPAT_INSTALL "Generate the install targets" ${PROJECT_IS_TOP_LEVEL})
option(WEBP_COMPAT_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
set(WEBP_COMPAT_REFERENCE "" CACHE FILEPATH
  "A shared build of the original libwebp 1.6 to compare with in the tests")
set(WEBP_COMPAT_REFERENCE_HEADERS "" CACHE PATH
  "The directory with the original webp/decode.h, for the interface test")

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The codec becomes part of both libraries, so it needs PIC and no exports.
if(NOT TARGET QuickWebP::quickwebp)
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(QUICKWEBP_BUILD_CLI OFF)
  set(QUICKWEBP_BUILD_TESTS OFF)
  set(QUICKWEBP_INSTALL OFF)
  add_subdirectory(../.. quickwebp EXCLUDE_FROM_ALL)
endif()
get_target_property(_type quickwebp TYPE)
get_target_property(_pic quickwebp POSITION_INDEPENDENT_CODE)
if(NOT _type STREQUAL "STATIC_LIBRARY" OR NOT _pic)
  message(FATAL_ERROR "The libwebp interface needs a static, position independent "
    "QuickWebP. Set BUILD_SHARED_LIBS OFF and CMAKE_POSITION_INDEPENDENT_CODE ON "
    "before adding it, or build compat/libwebp on its own.")
endif()
foreach(_feature LOSSY LOSSLESS DECODE)
  if(QUICKWEBP_NO_${_feature})
    message(FATAL_ERROR "The libwebp interface needs QUICKWEBP_NO_${_feature} OFF")
  endif()
endforeach()

# Every object of the codec, including the kernels for other instruction sets.
set(_codec "$<TARGET_OBJECTS:quickwebp>")
foreach(_level base sse41 avx2)
  if(TARGET quickwebp_pixels_${_level})
    list(APPEND _codec "$<TARGET_OBJECTS:quickwebp_pixels_${_level}>")
  endif()
endforeach()

add_library(webp_compat OBJECT
  src/config.c src/container.c src/decode.c src/distortion.c src/encode.c
  src/encode_alpha.c src/encode_vp8.c src/jpeg_size.c src/memory.c src/output.c src/picture.c
  src/rescale.c src/sharp.c src/vp8_rows.c src/vp8l_rows.c)
target_include_directories(webp_compat PRIVATE include src)
target_link_libraries(webp_compat PRIVATE quickwebp_codec_flags)
set_target_properties(webp_compat PROPERTIES C_EXTENSIONS OFF
  C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
if(TARGET quickwebp_pixels_avx2)
  target_compile_definitions(webp_compat PRIVATE QUICKWEBP_X86_DISPATCH=1)
endif()
if(NOT MSVC)
  # The shared kernels are static functions, and no file needs all of them.
  target_compile_options(webp_compat PRIVATE -Wall -Wextra -Wno-unused-function
    "-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=compat/libwebp")
endif()

# Exactly the functions declared in the public headers.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS cmake/symbols.txt)
file(STRINGS cmake/symbols.txt _symbols)
if(WIN32)
  list(JOIN _symbols "\n  " _text)
  set(_exports "${CMAKE_CURRENT_BINARY_DIR}/webp.def")
  file(CONFIGURE OUTPUT "${_exports}" CONTENT "EXPORTS\n  ${_text}\n" @ONLY)
elseif(APPLE)
  list(JOIN _symbols "\n_" _text)
  set(_exports "${CMAKE_CURRENT_BINARY_DIR}/webp.exports")
  file(CONFIGURE OUTPUT "${_exports}" CONTENT "_${_text}\n" @ONLY)
else()
  list(JOIN _symbols ";\n    " _text)
  set(_exports "${CMAKE_CURRENT_BINARY_DIR}/webp.map")
  file(CONFIGURE OUTPUT "${_exports}"
    CONTENT "{\n  global:\n    ${_text};\n  local:\n    *;\n};\n" @ONLY)
endif()

add_library(webp SHARED $<TARGET_OBJECTS:webp_compat> ${_codec})
add_library(webp_static STATIC $<TARGET_OBJECTS:webp_compat> ${_codec})
add_library(WebP::webp ALIAS webp)
add_library(WebP::webp_static ALIAS webp_static)
foreach(_target webp webp_static)
  target_include_directories(${_target} PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
  set_target_properties(${_target} PROPERTIES LINKER_LANGUAGE C)
endforeach()
# The library version of libwebp 1.6.0 (libtool 9:0:2), so programs that were
# linked with it accept this one.
set_target_properties(webp PROPERTIES VERSION 7.2.0 SOVERSION 7
  MACHO_CURRENT_VERSION 10.0.0 MACHO_COMPATIBILITY_VERSION 10.0.0
  LINK_DEPENDS "${_exports}")
if(WIN32)
  set_target_properties(webp PROPERTIES OUTPUT_NAME libwebp PREFIX "")
  if(MINGW)
    # The MinGW import library already has the lib prefix. This gives
    # -lwebp a matching libwebp.dll.a and -static a matching libwebp.a.
    set_target_properties(webp PROPERTIES ARCHIVE_OUTPUT_NAME webp)
    set_target_properties(webp_static PROPERTIES OUTPUT_NAME webp)
  endif()
  target_sources(webp PRIVATE "${_exports}")
else()
  set_target_properties(webp_static PROPERTIES OUTPUT_NAME webp)
endif()
set(_private_libs "")
if(APPLE)
  target_link_options(webp PRIVATE LINKER:-dead_strip
    "LINKER:-exported_symbols_list,${_exports}")
elseif(NOT WIN32)
  set(_private_libs "-lm")
  target_link_options(webp PRIVATE LINKER:-z,relro LINKER:-z,nodelete
    LINKER:-Bsymbolic-functions "LINKER:--version-script,${_exports}")
  target_link_libraries(webp PRIVATE m)
  target_link_libraries(webp_static PUBLIC m)
  if(NOT QUICKWEBP_NO_THREADS)
    find_package(Threads REQUIRED)
    target_link_libraries(webp PRIVATE Threads::Threads)
    target_link_libraries(webp_static PUBLIC Threads::Threads)
    string(APPEND _private_libs " -pthread")
  endif()
endif()

if(WEBP_COMPAT_INSTALL)
  install(TARGETS webp webp_static EXPORT WebPTargets
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(FILES include/webp/decode.h include/webp/encode.h include/webp/types.h
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/webp")
  set(_package "${CMAKE_INSTALL_LIBDIR}/cmake/WebP")
  install(EXPORT WebPTargets NAMESPACE WebP:: DESTINATION "${_package}")
  configure_package_config_file(cmake/WebPConfig.cmake.in WebPConfig.cmake
    INSTALL_DESTINATION "${_package}" PATH_VARS CMAKE_INSTALL_INCLUDEDIR)
  write_basic_package_version_file(WebPConfigVersion.cmake COMPATIBILITY SameMajorVersion)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/WebPConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/WebPConfigVersion.cmake" DESTINATION "${_package}")
  # Relative to the installed file, so that `cmake --install --prefix` works.
  set(_pc_prefix "${CMAKE_INSTALL_PREFIX}")
  if(NOT IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
    file(RELATIVE_PATH _pc_prefix "/${CMAKE_INSTALL_LIBDIR}/pkgconfig" "/")
    string(REGEX REPLACE "/$" "" _pc_prefix "\${pcfiledir}/${_pc_prefix}")
  endif()
  foreach(_dir LIBDIR INCLUDEDIR)
    if(IS_ABSOLUTE "${CMAKE_INSTALL_${_dir}}")
      set(_pc_${_dir} "${CMAKE_INSTALL_${_dir}}")
    else()
      set(_pc_${_dir} "\${prefix}/${CMAKE_INSTALL_${_dir}}")
    endif()
  endforeach()
  configure_file(cmake/libwebp.pc.in libwebp.pc @ONLY)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/libwebp.pc"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig")
  set(_docs "${CMAKE_INSTALL_DATADIR}/doc/quickwebp-libwebp")
  install(FILES NOTICE README.md DESTINATION "${_docs}")
  install(FILES ../../LICENSE DESTINATION "${_docs}")
  install(FILES ../../NOTICE RENAME QuickWebP-NOTICE DESTINATION "${_docs}")
  if(QUICKWEBP_SIMDE_DIR AND EXISTS "${QUICKWEBP_SIMDE_DIR}/COPYING")
    install(FILES "${QUICKWEBP_SIMDE_DIR}/COPYING" RENAME SIMDe-LICENSE.txt
      DESTINATION "${_docs}")
  endif()
endif()

if(WEBP_COMPAT_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
