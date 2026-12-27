# SPDX-License-Identifier: Apache-2.0
# Optional image libraries are linked only into this executable.

set(QUICKWEBP_CLI_PNG AUTO CACHE STRING
    "PNG support in the command-line tool: AUTO (if libpng is found), ON or OFF")
set_property(CACHE QUICKWEBP_CLI_PNG PROPERTY STRINGS AUTO ON OFF)
if(NOT QUICKWEBP_CLI_PNG MATCHES "^(AUTO|ON|OFF)$")
  message(FATAL_ERROR "QUICKWEBP_CLI_PNG must be AUTO, ON or OFF")
endif()

add_executable(quickwebp_cli main.c info.c files.c paths.c images.c png.c jpeg.c)
set_target_properties(quickwebp_cli PROPERTIES
  OUTPUT_NAME quickwebp
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  C_EXTENSIONS OFF)
target_link_libraries(quickwebp_cli PRIVATE ${_library} quickwebp_hardening)
if(WIN32)
  target_sources(quickwebp_cli PRIVATE windows.c)
  if(MINGW)
    target_link_options(quickwebp_cli PRIVATE -municode)
  endif()
endif()
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(quickwebp_cli PRIVATE -Wall -Wextra)
endif()

if(QUICKWEBP_CLI_PNG STREQUAL "AUTO")
  find_package(PNG 1.6 QUIET)
elseif(QUICKWEBP_CLI_PNG)
  find_package(PNG 1.6 REQUIRED)
endif()
if(QUICKWEBP_CLI_PNG AND PNG_FOUND)
  target_link_libraries(quickwebp_cli PRIVATE PNG::PNG)
  if(UNIX AND NOT APPLE)
    target_link_libraries(quickwebp_cli PRIVATE m)
  endif()
  target_compile_definitions(quickwebp_cli PRIVATE QUICKWEBP_CLI_PNG)
  message(STATUS "quickwebp command-line tool: PNG enabled")
else()
  message(STATUS "quickwebp command-line tool: PNG disabled")
endif()

set(QUICKWEBP_CLI_JPEG AUTO CACHE STRING "JPEG input in the CLI: AUTO, ON or OFF")
set_property(CACHE QUICKWEBP_CLI_JPEG PROPERTY STRINGS AUTO ON OFF)
if(QUICKWEBP_CLI_JPEG STREQUAL "AUTO")
  find_package(libjpeg-turbo 3 CONFIG QUIET)
elseif(QUICKWEBP_CLI_JPEG STREQUAL "ON")
  find_package(libjpeg-turbo 3 CONFIG REQUIRED)
elseif(NOT QUICKWEBP_CLI_JPEG STREQUAL "OFF")
  message(FATAL_ERROR "QUICKWEBP_CLI_JPEG must be AUTO, ON or OFF")
endif()
if(QUICKWEBP_CLI_JPEG AND (TARGET libjpeg-turbo::turbojpeg OR
                           TARGET libjpeg-turbo::turbojpeg-static))
  if(TARGET libjpeg-turbo::turbojpeg-static)
    target_link_libraries(quickwebp_cli PRIVATE libjpeg-turbo::turbojpeg-static)
  else()
    target_link_libraries(quickwebp_cli PRIVATE libjpeg-turbo::turbojpeg)
  endif()
  target_compile_definitions(quickwebp_cli PRIVATE QUICKWEBP_CLI_JPEG)
  message(STATUS "quickwebp command-line tool: JPEG enabled")
elseif(QUICKWEBP_CLI_JPEG STREQUAL "ON")
  message(FATAL_ERROR "JPEG input requires the TurboJPEG API")
else()
  message(STATUS "quickwebp command-line tool: JPEG disabled")
endif()

if(QUICKWEBP_INSTALL)
  include(GNUInstallDirs)
  # Find a shared codec library next to the installed bin directory.
  if(NOT CMAKE_INSTALL_RPATH)
    file(RELATIVE_PATH quickwebp_cli_lib
      "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBDIR}")
    if(APPLE)
      set_target_properties(quickwebp_cli PROPERTIES
        INSTALL_RPATH "@loader_path/${quickwebp_cli_lib}")
    elseif(UNIX)
      set_target_properties(quickwebp_cli PROPERTIES
        INSTALL_RPATH "$ORIGIN/${quickwebp_cli_lib}")
    endif()
  endif()
  install(TARGETS quickwebp_cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    COMPONENT runtime)
endif()

# Python runs the tests only. The tool itself does not use it.
if(QUICKWEBP_BUILD_TESTS)
  enable_testing()
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    set(_cli_tests "")
    if(QUICKWEBP_NO_LOSSLESS)
      set(_cli_tests CliTest.test_lossy_efforts_keep_alpha CliTest.test_help
        CliTest.test_available_formats)
    elseif(QUICKWEBP_NO_LOSSY)
      set(_cli_tests CliTest.test_lossless_efforts_keep_every_byte CliTest.test_help
        CliTest.test_available_formats CliTest.test_netpbm_input CliTest.test_netpbm_output
        CliTest.test_bad_images CliTest.test_bad_webp CliTest.test_png_round_trip)
    endif()
    if(_cli_tests)
      list(APPEND _cli_tests CliTest.test_shortcuts CliTest.test_batch CliTest.test_json CliTest.test_jpeg)
    endif()
    add_test(NAME quickwebp_cli
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_cli.py"
        "$<TARGET_FILE:quickwebp_cli>" ${_cli_tests})
    if(WIN32)
      set_property(TEST quickwebp_cli PROPERTY
        ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:${_library}>")
    endif()
  endif()
endif()
