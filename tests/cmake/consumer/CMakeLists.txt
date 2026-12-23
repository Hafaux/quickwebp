# A separate application. It uses the installed package, or the source tree
# if QUICKWEBP_SOURCE is set. The target names are the same either way.
cmake_minimum_required(VERSION 3.21)
project(QuickWebPConsumer LANGUAGES C)

if(QUICKWEBP_SOURCE)
  add_subdirectory("${QUICKWEBP_SOURCE}" quickwebp)
  if(TARGET check-link OR TARGET quickwebp_cli)
    message(FATAL_ERROR "A subproject should only build the codec")
  endif()
else()
  find_package(QuickWebP ${EXPECTED_VERSION} EXACT REQUIRED CONFIG COMPONENTS quickwebp)
  if(NOT QuickWebP_VERSION VERSION_EQUAL EXPECTED_VERSION)
    message(FATAL_ERROR "Unexpected version ${QuickWebP_VERSION}")
  endif()
endif()

add_executable(consumer main.c)
target_link_libraries(consumer PRIVATE QuickWebP::quickwebp)
