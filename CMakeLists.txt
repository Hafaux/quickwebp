cmake_minimum_required(VERSION 3.21...4.0)
project(QuickWebP VERSION 0.5.0 LANGUAGES C
  DESCRIPTION "Still WebP codec and RGBA sprite compositor")

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(CheckCSourceCompiles)
list(APPEND CMAKE_MODULE_PATH "${QuickWebP_SOURCE_DIR}/cmake")
include(QuickWebPSources)
include(QuickWebPSimde)

option(BUILD_SHARED_LIBS "Build shared libraries instead of static archives" ON)
option(QUICKWEBP_NO_THREADS "Omit the internal thread runtime" OFF)
option(QUICKWEBP_NO_LOSSY "Omit VP8 support" OFF)
option(QUICKWEBP_NO_LOSSLESS "Omit standalone VP8L images (ALPH is retained)" OFF)
option(QUICKWEBP_NO_DECODE "Build only encoders and header inspection" OFF)
option(QUICKWEBP_BUILD_SPRITES "Build QuickSprites alongside the codec" ON)
if(QUICKWEBP_NO_LOSSY AND QUICKWEBP_NO_LOSSLESS)
  message(FATAL_ERROR "Enable at least one of the lossy or lossless codecs")
endif()
option(QUICKWEBP_LTO "Use link-time optimization if the toolchain supports it" ON)
option(QUICKWEBP_INSTALL "Generate the install and package targets" ON)
option(QUICKWEBP_FETCH_SIMDE "Clone the pinned SIMDe if an x86-64 build finds none" OFF)
option(QUICKWEBP_X86_HWCAPS
  "On x86-64 Linux, also build SSSE3 and AVX2 variants for the dynamic loader" OFF)
option(QUICKWEBP_BUILD_CLI "Add the cli folder" ${PROJECT_IS_TOP_LEVEL})
option(QUICKWEBP_BUILD_TESTS "Build the native and package tests" ${PROJECT_IS_TOP_LEVEL})
set(QUICKWEBP_CPU "" CACHE STRING
  "Value for -mcpu (Arm) or -march (x86-64). Empty keeps the portable baseline, native targets this machine")
set(QUICKWEBP_PYTHON_ACCELERATOR AUTO CACHE STRING
  "Build the optional CPython batch accelerator: AUTO, ON or OFF")
set_property(CACHE QUICKWEBP_PYTHON_ACCELERATOR PROPERTY STRINGS AUTO ON OFF)

if(PROJECT_IS_TOP_LEVEL)
  get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
  if(NOT _multi_config AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
  endif()
  # Keep the libraries and the Python accelerator side by side.
  if(NOT CMAKE_LIBRARY_OUTPUT_DIRECTORY)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${QuickWebP_BINARY_DIR}/lib")
  endif()
  if(NOT CMAKE_ARCHIVE_OUTPUT_DIRECTORY)
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${QuickWebP_BINARY_DIR}/lib")
  endif()
  if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${QuickWebP_BINARY_DIR}/bin")
  endif()
endif()

# Toolchain and target.
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  message(FATAL_ERROR "Use GCC, Clang or clang-cl for the SIMD vector extensions.")
endif()
set(_clang_option "")
if(MSVC)
  set(_clang_option "/clang:")
endif()
if(QUICKWEBP_NO_DECODE)
  set(QUICKWEBP_BUILD_SPRITES OFF)
  set(QUICKWEBP_BUILD_CLI OFF)
endif()
if(NOT QUICKWEBP_BUILD_SPRITES OR NOT BUILD_SHARED_LIBS)
  set(QUICKWEBP_PYTHON_ACCELERATOR OFF)
endif()
if(NOT APPLE AND NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "QuickWebP supports Linux, macOS and Windows")
endif()
# Ask the compiler. CMAKE_SYSTEM_PROCESSOR names the host if a cross-build
# only sets the compiler target.
check_c_source_compiles("
#if !defined(__aarch64__) || !defined(__LP64__) || !defined(__LITTLE_ENDIAN__)
#error
#endif
int main(void) { return 0; }" QUICKWEBP_TARGET_ARM64)
check_c_source_compiles("
#if !defined(__x86_64__) && !defined(_M_X64)
#error
#endif
int main(void) { return sizeof(void*) == 8 ? 0 : 1; }" QUICKWEBP_TARGET_X64)
if(QUICKWEBP_TARGET_ARM64 AND NOT WIN32)
  set(_family arm)
  set(_cpu_flag -mcpu)
elseif(QUICKWEBP_TARGET_X64)
  set(_family x86)
  set(_cpu_flag -march)
else()
  message(FATAL_ERROR "QuickWebP targets one 64-bit architecture per build: "
    "AArch64 on Linux and macOS, or x86-64")
endif()

set(_dispatch_default OFF)
if(_family STREQUAL "x86" AND NOT QUICKWEBP_CPU AND NOT QUICKWEBP_X86_HWCAPS)
  set(_dispatch_default ON)
endif()
option(QUICKWEBP_X86_DISPATCH
  "Include SSE2, SSE4.1 and AVX2 pixel kernels in a single x86-64 library" ${_dispatch_default})
if(QUICKWEBP_X86_DISPATCH AND
    (NOT _family STREQUAL "x86" OR QUICKWEBP_CPU OR QUICKWEBP_X86_HWCAPS))
  message(FATAL_ERROR "Use runtime dispatch with a baseline x86-64 build. Disable QUICKWEBP_X86_DISPATCH for a fixed CPU or glibc-hwcaps.")
endif()

set(_lto "")
if(QUICKWEBP_LTO AND BUILD_SHARED_LIBS AND NOT MSVC)
  # GNU ld needs a plugin for LLVM bitcode. Prefer the configured linker and
  # then try LLD, which most Clang installations include.
  set(_saved_flags "${CMAKE_REQUIRED_FLAGS}")
  set(CMAKE_REQUIRED_FLAGS "${_saved_flags} -flto")
  check_c_source_compiles("int main(void) { return 0; }" QUICKWEBP_HAVE_LTO)
  if(QUICKWEBP_HAVE_LTO)
    set(_lto -flto)
  elseif(NOT APPLE)
    set(CMAKE_REQUIRED_FLAGS "${_saved_flags} -flto -fuse-ld=lld")
    check_c_source_compiles("int main(void) { return 0; }" QUICKWEBP_HAVE_LLD_LTO)
    if(QUICKWEBP_HAVE_LLD_LTO)
      set(_lto -flto -fuse-ld=lld)
    endif()
  endif()
  set(CMAKE_REQUIRED_FLAGS "${_saved_flags}")
  if(NOT _lto)
    message(STATUS "QuickWebP: building without LTO. Install LLD to enable it.")
  endif()
endif()

# Build helpers are private to the source directory.
set(_thread_dependency OFF)
set(_codec_platform "")
set(_sprite_platform "")
add_library(quickwebp_flags INTERFACE)
target_compile_features(quickwebp_flags INTERFACE c_std_11)
if(PROJECT_IS_TOP_LEVEL)
  if(MSVC)
    target_compile_options(quickwebp_flags INTERFACE /W3)
  else()
    target_compile_options(quickwebp_flags INTERFACE -Wall -Wextra)
  endif()
endif()
if(QUICKWEBP_CPU)
  target_compile_options(quickwebp_flags INTERFACE "${_clang_option}${_cpu_flag}=${QUICKWEBP_CPU}")
elseif(QUICKWEBP_X86_DISPATCH)
  # Apple Clang and some distribution builds start above SSE2. Make the
  # probe and all code outside the specialized kernels safe on that floor.
  target_compile_options(quickwebp_flags INTERFACE ${_clang_option}-march=x86-64)
endif()
if(QUICKWEBP_NO_THREADS)
  target_compile_definitions(quickwebp_flags INTERFACE QUICKWEBP_NO_THREADS=1)
endif()
add_library(quickwebp_codec_flags INTERFACE)
target_link_libraries(quickwebp_codec_flags INTERFACE quickwebp_flags)
target_include_directories(quickwebp_codec_flags INTERFACE
  "${QuickWebP_SOURCE_DIR}" "${QuickWebP_SOURCE_DIR}/native")

if(APPLE)
  target_compile_definitions(quickwebp_flags INTERFACE _DARWIN_C_SOURCE)
elseif(WIN32)
  target_compile_definitions(quickwebp_flags INTERFACE _WIN32_WINNT=0x0601)
  target_include_directories(quickwebp_codec_flags INTERFACE
    "${QuickWebP_SOURCE_DIR}/platform/windows")
  if(NOT QUICKWEBP_NO_THREADS)
    set(_codec_platform "${QuickWebP_SOURCE_DIR}/platform/windows/threads.c")
  endif()
else()
  target_compile_definitions(quickwebp_flags INTERFACE _GNU_SOURCE QS_NO_SME)
  target_include_directories(quickwebp_flags INTERFACE
    "${QuickWebP_SOURCE_DIR}/platform/linux")
  target_link_libraries(quickwebp_flags INTERFACE m)
  if(NOT QUICKWEBP_NO_THREADS)
    find_package(Threads REQUIRED)
    set(_thread_dependency ON)
    target_link_libraries(quickwebp_flags INTERFACE Threads::Threads)
    set(_codec_platform "${QuickWebP_SOURCE_DIR}/platform/linux/threads.c")
    set(_sprite_platform "${_codec_platform}")
  endif()
  if(_family STREQUAL "arm")
    target_include_directories(quickwebp_codec_flags INTERFACE
      "${QuickWebP_SOURCE_DIR}/platform/linux/arm")
  endif()
endif()
if(_family STREQUAL "x86")
  quickwebp_find_simde(QUICKWEBP_SIMDE_DIR)
  if(NOT WIN32)
    target_include_directories(quickwebp_codec_flags INTERFACE
      "${QuickWebP_SOURCE_DIR}/platform/linux/simde")
  endif()
  target_include_directories(quickwebp_codec_flags SYSTEM INTERFACE
    "${QUICKWEBP_SIMDE_DIR}")
endif()
if(MSVC)
  target_compile_options(quickwebp_flags INTERFACE /fp:precise)
else()
  target_compile_options(quickwebp_flags INTERFACE -ffp-contract=off)
endif()

quickwebp_sources(_codec_sources)
if(BUILD_SHARED_LIBS)
  quickwebp_write_exports(_exports)
  if(NOT QUICKWEBP_NO_DECODE)
    list(APPEND _codec_sources "${QuickWebP_SOURCE_DIR}/bridge.c")
  endif()
endif()
set(_sprite_sources "")
if(QUICKWEBP_BUILD_SPRITES)
  foreach(name pack raster render)
    list(APPEND _sprite_sources "${QuickWebP_SOURCE_DIR}/sprites/${name}.c")
  endforeach()
endif()

function(_quickwebp_library target name)
  set_target_properties(${target} PROPERTIES
    OUTPUT_NAME ${name}
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    C_EXTENSIONS OFF
    C_VISIBILITY_PRESET hidden)
  if(NOT MSVC)
    target_compile_options(${target} PRIVATE
      "-ffile-prefix-map=${QuickWebP_SOURCE_DIR}=.")
  endif()
  if(NOT APPLE AND NOT MSVC)
    target_compile_options(${target} PRIVATE -ffunction-sections -fdata-sections)
  endif()
  if(NOT BUILD_SHARED_LIBS)
    # Export transitive static dependencies, including to find_package users.
    if(_thread_dependency)
      target_link_libraries(${target} PUBLIC Threads::Threads)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      target_link_libraries(${target} PUBLIC m)
    endif()
    return()
  endif()
  target_compile_options(${target} PRIVATE ${_lto})
  target_link_options(${target} PRIVATE ${_lto})
  if(APPLE)
    target_link_options(${target} PRIVATE LINKER:-dead_strip)
  elseif(WIN32)
    set_target_properties(${target} PROPERTIES PREFIX "")
    if(NOT MSVC)
      target_link_options(${target} PRIVATE -static)
    endif()
  else()
    if(NOT QUICKWEBP_NO_THREADS)
      target_link_options(${target} PRIVATE LINKER:-z,nodelete)
    endif()
    target_link_options(${target} PRIVATE LINKER:-z,relro
      LINKER:-Bsymbolic-functions LINKER:--gc-sections)
    if(NOT CMAKE_C_FLAGS MATCHES "-fsanitize")
      target_link_options(${target} PRIVATE LINKER:-z,defs)
    endif()
  endif()
endfunction()

# Only the selected pixel kernels are compiled for multiple instruction sets.
# Keep these objects out of LTO so ISA-specific instructions stay inside them.
function(_quickwebp_kernels target)
  set(units "")
  if(NOT QUICKWEBP_NO_LOSSY)
    list(APPEND units vp8/convert.c vp8/analyze.c)
    if(NOT QUICKWEBP_NO_DECODE)
      list(APPEND units vp8/read_rgba.c)
    endif()
  endif()
  if(NOT QUICKWEBP_NO_DECODE)
    list(APPEND units vp8l/read_simd.c)
  endif()
  if(NOT QUICKWEBP_NO_LOSSLESS)
    list(APPEND units vp8l/write_simd.c)
  endif()
  target_compile_definitions(${target} PRIVATE QUICKWEBP_X86_DISPATCH=1)
  foreach(level base sse41 avx2)
    set(kernel "${target}_pixels_${level}")
    add_library(${kernel} OBJECT ${units})
    if(NOT QUICKWEBP_NO_LOSSY AND NOT level STREQUAL "base")
      target_sources(${kernel} PRIVATE vp8/write_block.c)
      target_compile_definitions(${kernel} PRIVATE QW_BLOCK_KERNEL=qw_block_${level})
    endif()
    set_target_properties(${kernel} PROPERTIES C_EXTENSIONS OFF
      POSITION_INDEPENDENT_CODE ON INTERPROCEDURAL_OPTIMIZATION OFF)
    target_link_libraries(${kernel} PRIVATE quickwebp_codec_flags)
    target_compile_definitions(${kernel} PRIVATE QUICKWEBP_X86_DISPATCH=1
      qw_import=qw_import_${level} qw_import_mapped=qw_import_mapped_${level}
      qw_analyze=qw_analyze_${level} QW_COLOR_ROWS=qw_color_rows_${level}
      QW_READ_PIXELS=qw_read_pixels_${level} QW_WRITE_PIXELS=qw_write_pixels_${level})
    if(level STREQUAL "sse41")
      target_compile_options(${kernel} PRIVATE ${_clang_option}-msse4.1)
    elseif(level STREQUAL "avx2")
      target_compile_options(${kernel} PRIVATE ${_clang_option}-mavx2)
    endif()
    target_sources(${target} PRIVATE $<TARGET_OBJECTS:${kernel}>)
  endforeach()
endfunction()

function(_quickwebp_add_codec target)
  add_library(${target} ${_codec_sources} ${_codec_platform})
  target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:quickwebp_codec_flags>)
  foreach(feature LOSSLESS LOSSY DECODE THREADS)
    if(QUICKWEBP_NO_${feature})
      target_compile_definitions(${target} PUBLIC QUICKWEBP_NO_${feature}=1)
    endif()
  endforeach()
  if(QUICKWEBP_X86_DISPATCH)
    _quickwebp_kernels(${target})
  endif()
  _quickwebp_library(${target} quickwebp)
  if(BUILD_SHARED_LIBS)
    if(WIN32)
      target_sources(${target} PRIVATE "${_exports}")
    else()
      set_target_properties(${target} PROPERTIES
        C_VISIBILITY_PRESET default LINK_DEPENDS "${_exports}")
      if(APPLE)
        target_link_options(${target} PRIVATE "LINKER:-exported_symbols_list,${_exports}")
      else()
        target_link_options(${target} PRIVATE "LINKER:--version-script,${_exports}")
      endif()
    endif()
  endif()
endfunction()

function(_quickwebp_add_sprites target)
  add_library(${target} ${_sprite_sources} ${_sprite_platform})
  target_compile_definitions(${target} PRIVATE QS_BUILD)
  if(NOT BUILD_SHARED_LIBS)
    target_compile_definitions(${target} PUBLIC QS_STATIC=1)
  endif()
  target_include_directories(${target} PRIVATE "${QuickWebP_SOURCE_DIR}/native")
  target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:quickwebp_flags>)
  _quickwebp_library(${target} quicksprites)
endfunction()

set(_include_dir "${CMAKE_INSTALL_INCLUDEDIR}/quickwebp")
_quickwebp_add_codec(quickwebp)
target_include_directories(quickwebp INTERFACE
  "$<BUILD_INTERFACE:${QuickWebP_SOURCE_DIR}/native>"
  "$<INSTALL_INTERFACE:${_include_dir}>")
add_library(QuickWebP::quickwebp ALIAS quickwebp)
set(_libraries quickwebp)
set(_headers native/wll.h)
if(QUICKWEBP_BUILD_SPRITES)
  _quickwebp_add_sprites(quicksprites)
  target_include_directories(quicksprites INTERFACE
    "$<BUILD_INTERFACE:${QuickWebP_SOURCE_DIR}/native>"
    "$<BUILD_INTERFACE:${QuickWebP_SOURCE_DIR}/sprites>"
    "$<INSTALL_INTERFACE:${_include_dir}>")
  add_library(QuickWebP::quicksprites ALIAS quicksprites)
  list(APPEND _libraries quicksprites)
  list(APPEND _headers sprites/quicksprites.h)
endif()

# glibc 2.33 and later load the best variant for linked applications.
set(_variants "")
if(QUICKWEBP_X86_HWCAPS)
  if(NOT _family STREQUAL "x86" OR APPLE OR WIN32 OR NOT BUILD_SHARED_LIBS)
    message(FATAL_ERROR "QUICKWEBP_X86_HWCAPS needs an x86-64 Linux target")
  endif()
  if(QUICKWEBP_CPU)
    message(FATAL_ERROR "QUICKWEBP_X86_HWCAPS needs the baseline QUICKWEBP_CPU")
  endif()
  get_target_property(_base_dir quickwebp LIBRARY_OUTPUT_DIRECTORY)
  if(NOT _base_dir)
    set(_base_dir "${QuickWebP_BINARY_DIR}/lib")
  endif()
  foreach(_variant "x86-64-v2 ssse3" "x86-64-v3 avx2")
    separate_arguments(_variant)
    list(GET _variant 0 _level)
    list(GET _variant 1 _isa)
    _quickwebp_add_codec(quickwebp_${_isa})
    set(_targets quickwebp_${_isa})
    if(QUICKWEBP_BUILD_SPRITES)
      _quickwebp_add_sprites(quicksprites_${_isa})
      list(APPEND _targets quicksprites_${_isa})
    endif()
    foreach(_target IN LISTS _targets)
      # Only the instructions checked by _qw_cpu, not the whole level.
      target_compile_options(${_target} PRIVATE -m${_isa})
      set_target_properties(${_target} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${_base_dir}/glibc-hwcaps/${_level}")
      list(APPEND _variants ${_target})
      if(QUICKWEBP_INSTALL)
        install(TARGETS ${_target} LIBRARY
          DESTINATION "${CMAKE_INSTALL_LIBDIR}/glibc-hwcaps/${_level}"
          COMPONENT runtime NAMELINK_COMPONENT development)
      endif()
    endforeach()
  endforeach()
  # The same probe as the Windows package, for loaders that use full paths.
  add_library(quickwebp_cpu MODULE "${QuickWebP_SOURCE_DIR}/platform/windows/cpu.c")
  target_compile_options(quickwebp_cpu PRIVATE -march=x86-64)
  set_target_properties(quickwebp_cpu PROPERTIES PREFIX "" OUTPUT_NAME _qw_cpu)
endif()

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
      "${QuickWebP_SOURCE_DIR}/sprites/python/collect.c")
    target_link_libraries(quickwebp_collect PRIVATE quickwebp_flags quicksprites)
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
  message(FATAL_ERROR "Use workbench/windows/build.py for the Windows accelerator")
endif()

if(QUICKWEBP_INSTALL)
  install(TARGETS ${_libraries} EXPORT QuickWebPTargets
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT runtime
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT runtime
      NAMELINK_COMPONENT development
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT development)
  install(FILES ${_headers}
    DESTINATION "${_include_dir}" COMPONENT development)
  # Next to the library because quicksprites.py looks for it there.
  foreach(_target quickwebp_collect quickwebp_cpu)
    if(TARGET ${_target})
      install(TARGETS ${_target}
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT python)
    endif()
  endforeach()

  set(_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/QuickWebP")
  configure_package_config_file(cmake/QuickWebPConfig.cmake.in
    "${QuickWebP_BINARY_DIR}/QuickWebPConfig.cmake"
    INSTALL_DESTINATION "${_package_dir}")
  # Minor releases may still change the interfaces before 1.0.
  write_basic_package_version_file(
    "${QuickWebP_BINARY_DIR}/QuickWebPConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion)
  install(EXPORT QuickWebPTargets NAMESPACE QuickWebP::
    DESTINATION "${_package_dir}" COMPONENT development)
  install(FILES
    "${QuickWebP_BINARY_DIR}/QuickWebPConfig.cmake"
    "${QuickWebP_BINARY_DIR}/QuickWebPConfigVersion.cmake"
    DESTINATION "${_package_dir}" COMPONENT development)

  # Binary distributions need to include these.
  install(FILES LICENSE NOTICE
    DESTINATION "${CMAKE_INSTALL_DOCDIR}" COMPONENT runtime)
  if(EXISTS "${QuickWebP_SOURCE_DIR}/SECURITY.md")
    install(FILES SECURITY.md DESTINATION "${CMAKE_INSTALL_DOCDIR}" COMPONENT runtime)
  endif()
  if(_family STREQUAL "x86" AND EXISTS "${QUICKWEBP_SIMDE_DIR}/COPYING")
    install(FILES "${QUICKWEBP_SIMDE_DIR}/COPYING" RENAME SIMDe-LICENSE.txt
      DESTINATION "${CMAKE_INSTALL_DOCDIR}" COMPONENT runtime)
  endif()
endif()

if(QUICKWEBP_BUILD_CLI)
  add_subdirectory(cli)
endif()

if(QUICKWEBP_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests/cmake)
endif()

message(STATUS "QuickWebP ${PROJECT_VERSION}: ${CMAKE_SYSTEM_NAME} ${_family}, "
  "CPU '${QUICKWEBP_CPU}', LTO '${_lto}'")
