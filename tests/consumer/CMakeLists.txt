# A separate application. It uses the installed package, or the source tree
# if QUICKWEBP_SOURCE is set. The target names are the same either way.
cmake_minimum_required(VERSION 3.21)
project(QuickWebPConsumer LANGUAGES C)

if(QUICKWEBP_SOURCE)
  add_subdirectory("${QUICKWEBP_SOURCE}" quickwebp)
  if(TARGET embedding OR TARGET quickwebp_cli)
    message(FATAL_ERROR "A subproject should only build the codec")
  endif()
else()
  if(BUILD_SHARED_LIBS)
    set(CMAKE_DISABLE_FIND_PACKAGE_Threads ON)
  endif()
  find_package(WebP 1.6 CONFIG REQUIRED COMPONENTS webp webpmux webpdemux)
  # The standalone example needs to compile with just the public include root.
  add_library(examples OBJECT ../native/embedding.c)
  target_include_directories(examples PRIVATE "${WebP_INCLUDE_DIRS}")
endif()

get_target_property(webp_includes WebP::webp INTERFACE_INCLUDE_DIRECTORIES)
if(webp_includes MATCHES "/webp/?(>|;|$)")
  message(FATAL_ERROR "WebP::webp exposes bare types.h, encode.h and decode.h")
endif()

add_executable(consumer main.c)
target_link_libraries(consumer PRIVATE WebP::webpmux WebP::webpdemux WebP::webp)
