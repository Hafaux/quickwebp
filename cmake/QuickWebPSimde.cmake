# Locate SIMDe, which provides the NEON vocabulary on x86-64. Arm builds do
# not use it. The headers are only needed to build the libraries.
#
# Search order: SIMDE_ROOT as a CMake variable, then from the environment,
# then the system include path. Nothing is downloaded unless
# QUICKWEBP_FETCH_SIMDE is on.
set(QUICKWEBP_SIMDE_VERSION 0.8.4)
set(QUICKWEBP_SIMDE_MINIMUM 0.8.0)
set(QUICKWEBP_SIMDE_COMMIT 2a00b791016f71a2f49e2a51553e53987ad28a58)

function(_quickwebp_simde_version dir out)
  file(STRINGS "${dir}/simde/simde-common.h" lines
    REGEX "define SIMDE_VERSION_(MAJOR|MINOR|MICRO) [0-9]+")
  string(REGEX REPLACE "[^0-9;]" "" version "${lines}")
  string(REPLACE ";" "." version "${version}")
  set(${out} "${version}" PARENT_SCOPE)
endfunction()

function(quickwebp_find_simde out)
  set(hints "")
  if(SIMDE_ROOT)
    set(hints "${SIMDE_ROOT}")
  elseif(NOT "$ENV{SIMDE_ROOT}" STREQUAL "")
    set(hints "$ENV{SIMDE_ROOT}")
  endif()
  if(hints)
    # An explicit location must work. Do not fall back to another copy.
    set(dir "${hints}")
    if(NOT EXISTS "${dir}/simde/arm/neon.h")
      message(FATAL_ERROR "SIMDE_ROOT=${dir} has no simde/arm/neon.h")
    endif()
  else()
    find_path(QUICKWEBP_SIMDE_INCLUDE_DIR simde/arm/neon.h)
    mark_as_advanced(QUICKWEBP_SIMDE_INCLUDE_DIR)
    set(dir "${QUICKWEBP_SIMDE_INCLUDE_DIR}")
    if(dir AND QUICKWEBP_FETCH_SIMDE)
      # Distributions ship old copies. Fetch the pinned one instead of failing.
      _quickwebp_simde_version("${dir}" version)
      if(version VERSION_LESS QUICKWEBP_SIMDE_MINIMUM)
        set(dir "")
      endif()
    endif()
    if(NOT dir AND QUICKWEBP_FETCH_SIMDE)
      _quickwebp_fetch_simde(dir)
    endif()
    if(NOT dir)
      message(FATAL_ERROR
        "The x86-64 build needs the SIMDe ${QUICKWEBP_SIMDE_VERSION} headers. "
        "Set SIMDE_ROOT to a checkout, or pass -DQUICKWEBP_FETCH_SIMDE=ON to "
        "clone the pinned commit. See docs/build.md.")
    endif()
  endif()
  _quickwebp_simde_version("${dir}" version)
  if(version VERSION_LESS QUICKWEBP_SIMDE_MINIMUM)
    message(FATAL_ERROR "SIMDe ${version} at ${dir} is too old. QuickWebP "
      "needs ${QUICKWEBP_SIMDE_MINIMUM} or later.")
  elseif(NOT version VERSION_EQUAL QUICKWEBP_SIMDE_VERSION)
    message(WARNING "Found SIMDe ${version} at ${dir}. QuickWebP is tested "
      "with ${QUICKWEBP_SIMDE_VERSION}. Run the tests before using this build.")
  endif()
  message(STATUS "QuickWebP: SIMDe ${version} at ${dir}")
  set(${out} "${dir}" PARENT_SCOPE)
endfunction()

function(_quickwebp_fetch_simde out)
  find_package(Git REQUIRED)
  set(dir "${QuickWebP_BINARY_DIR}/_deps/simde-${QUICKWEBP_SIMDE_VERSION}")
  if(NOT EXISTS "${dir}/.git")
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" -c advice.detachedHead=false clone --quiet
        --depth=1 --branch "v${QUICKWEBP_SIMDE_VERSION}"
        https://github.com/simd-everywhere/simde.git "${dir}"
      RESULT_VARIABLE status)
    if(status)
      message(FATAL_ERROR "Could not clone SIMDe")
    endif()
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
    WORKING_DIRECTORY "${dir}" OUTPUT_VARIABLE head
    OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT head STREQUAL QUICKWEBP_SIMDE_COMMIT)
    message(FATAL_ERROR "Expected SIMDe ${QUICKWEBP_SIMDE_COMMIT}, got ${head}")
  endif()
  set(${out} "${dir}" PARENT_SCOPE)
endfunction()
