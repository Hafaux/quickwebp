include(CheckCSourceCompiles)
include("${CMAKE_CURRENT_LIST_DIR}/QuickWebPSimde.cmake")

# Toolchain and target.
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  message(FATAL_ERROR "Use GCC, Clang or clang-cl for the SIMD vector extensions.")
endif()
set(_clang_option "")
if(MSVC)
  set(_clang_option "/clang:")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "QuickWebP needs a 64-bit target.")
endif()
if(NOT APPLE AND NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "QuickWebP supports Linux, macOS and Windows")
endif()
# Ask the compiler. CMAKE_SYSTEM_PROCESSOR names the host if a cross-build
# only sets the compiler target.
check_c_source_compiles("
#if !defined(__aarch64__) || !defined(__LP64__) || !defined(__AARCH64EL__)
#error
#endif
// Clang's arm_neon.h also needs this macro to choose little-endian lanes.
#if defined(__clang__) && !defined(__LITTLE_ENDIAN__)
#error
#endif
int main(void) { return 0; }" QUICKWEBP_TARGET_ARM64)
check_c_source_compiles("
#if !defined(__x86_64__) && !defined(_M_X64)
#error
#endif
int main(void) { return 0; }" QUICKWEBP_TARGET_X64)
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
  "Include SSE2, SSE4.1 and AVX2 pixel and codec-stage kernels in a single x86-64 library" ${_dispatch_default})
mark_as_advanced(QUICKWEBP_X86_DISPATCH QUICKWEBP_X86_HWCAPS QUICKWEBP_SIMDE_PORTABLE)
if(QUICKWEBP_X86_DISPATCH AND
    (NOT _family STREQUAL "x86" OR QUICKWEBP_CPU OR QUICKWEBP_X86_HWCAPS))
  message(FATAL_ERROR "Use runtime dispatch with a baseline x86-64 build. Disable QUICKWEBP_X86_DISPATCH for a fixed CPU or glibc-hwcaps.")
endif()

set(_lto "")
# With MinGW, GCC's LTO drops functions that only the .def file names. The DLL then
# exports them at address zero.
if(QUICKWEBP_LTO AND BUILD_SHARED_LIBS AND NOT MSVC
   AND NOT (MINGW AND CMAKE_C_COMPILER_ID STREQUAL "GNU"))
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
# Keep hardening private to the codec, command and language bindings.
add_library(quickwebp_hardening INTERFACE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  include(CheckCCompilerFlag)
  include(CMakePushCheckState)
  cmake_push_check_state()
  if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    # Clang can accept a flag and ignore it on this particular target.
    string(APPEND CMAKE_REQUIRED_FLAGS " -Werror=unused-command-line-argument")
  endif()
  set(_checks -fstack-protector-strong -fstack-clash-protection)
  if(_family STREQUAL "arm")
    list(APPEND _checks -mbranch-protection=standard)
  else()
    list(APPEND _checks -fcf-protection=full)
  endif()
  foreach(flag IN LISTS _checks)
    string(MAKE_C_IDENTIFIER "QUICKWEBP_HAS_${flag}" check)
    check_c_compiler_flag("${flag}" ${check})
    if(${check})
      target_compile_options(quickwebp_hardening INTERFACE "${flag}")
    endif()
  endforeach()
  cmake_pop_check_state()
  # Sanitizers check more than these wrappers and cannot see into them.
  if(NOT CMAKE_C_FLAGS MATCHES "_FORTIFY_SOURCE|-fsanitize")
    target_compile_options(quickwebp_hardening INTERFACE
      "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-D_FORTIFY_SOURCE=3>")
  endif()
  target_link_options(quickwebp_hardening INTERFACE
    LINKER:-z,relro LINKER:-z,now LINKER:-z,noexecstack)
elseif(MINGW AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND BUILD_SHARED_LIBS)
  include(CheckCCompilerFlag)
  check_c_compiler_flag("-mguard=cf -fstack-protector-strong" QUICKWEBP_HAS_GUARD)
  if(QUICKWEBP_HAS_GUARD)
    target_compile_options(quickwebp_hardening INTERFACE -mguard=cf -fstack-protector-strong)
    target_link_options(quickwebp_hardening INTERFACE -mguard=cf -fstack-protector-strong)
  endif()
endif()

add_library(quickwebp_flags INTERFACE)
target_link_libraries(quickwebp_flags INTERFACE quickwebp_hardening)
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
  "${QuickWebP_SOURCE_DIR}/src"
  "${QuickWebP_SOURCE_DIR}/include")

if(NOT APPLE)
  target_include_directories(quickwebp_flags INTERFACE
    "${QuickWebP_SOURCE_DIR}/src/platform/threads")
endif()
if(APPLE)
  target_compile_definitions(quickwebp_flags INTERFACE _DARWIN_C_SOURCE)
elseif(WIN32)
  target_compile_definitions(quickwebp_flags INTERFACE _WIN32_WINNT=0x0601)
  if(NOT QUICKWEBP_NO_THREADS)
    set(_codec_platform "${QuickWebP_SOURCE_DIR}/src/platform/threads/windows.c")
  endif()
else()
  target_compile_definitions(quickwebp_flags INTERFACE _GNU_SOURCE)
  target_link_libraries(quickwebp_flags INTERFACE m)
  if(NOT QUICKWEBP_NO_THREADS)
    find_package(Threads REQUIRED)
    set(_thread_dependency ON)
    target_link_libraries(quickwebp_flags INTERFACE Threads::Threads)
    set(_codec_platform "${QuickWebP_SOURCE_DIR}/src/platform/threads/linux.c")
  endif()
  if(_family STREQUAL "arm")
    target_include_directories(quickwebp_codec_flags INTERFACE
      "${QuickWebP_SOURCE_DIR}/src/platform/arm")
  endif()
endif()
if(QUICKWEBP_SIMDE_PORTABLE OR _family STREQUAL "x86")
  quickwebp_find_simde(QUICKWEBP_SIMDE_DIR)
  target_include_directories(quickwebp_codec_flags INTERFACE
    "${QuickWebP_SOURCE_DIR}/src/platform/x86")
  target_include_directories(quickwebp_codec_flags SYSTEM INTERFACE
    "${QUICKWEBP_SIMDE_DIR}")
  if(QUICKWEBP_SIMDE_PORTABLE)
    target_compile_definitions(quickwebp_codec_flags INTERFACE SIMDE_NO_NATIVE=1)
  endif()
endif()
if(MSVC)
  target_compile_options(quickwebp_flags INTERFACE /fp:precise)
else()
  target_compile_options(quickwebp_flags INTERFACE -ffp-contract=off)
endif()
