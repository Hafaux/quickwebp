include("${CMAKE_CURRENT_LIST_DIR}/QuickWebPSources.cmake")

quickwebp_sources(_codec_sources)
if(BUILD_SHARED_LIBS)
  quickwebp_write_exports(_exports)
  if(QUICKWEBP_CORE_ONLY AND NOT QUICKWEBP_NO_DECODE)
    list(APPEND _codec_sources "${QuickWebP_SOURCE_DIR}/bindings/python/bridge.c")
  endif()
endif()

if(NOT QUICKWEBP_CORE_ONLY)
  set(_webp_sources config container decode distortion encode encode_alpha encode_vp8
    jpeg_size memory output picture rescale sharp vp8_rows vp8l_rows)
  list(TRANSFORM _webp_sources PREPEND "${_webp_dir}/")
  list(TRANSFORM _webp_sources APPEND ".c")
  list(APPEND _codec_sources ${_webp_sources})
  if(NOT MSVC)
    set_source_files_properties(${_webp_sources} PROPERTIES COMPILE_OPTIONS -Wno-unused-function)
  endif()
endif()

function(_quickwebp_library target)
  target_include_directories(${target} PUBLIC
    "$<BUILD_INTERFACE:${QuickWebP_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
  set_target_properties(${target} PROPERTIES
    OUTPUT_NAME quickwebp
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    C_EXTENSIONS OFF
    C_VISIBILITY_PRESET hidden)
  if(NOT QUICKWEBP_CORE_ONLY)
    # libwebp 1.6.0 uses libtool 9:0:2.
    set_target_properties(${target} PROPERTIES OUTPUT_NAME webp VERSION 7.2.0 SOVERSION 7
      MACHO_CURRENT_VERSION 10.0.0 MACHO_COMPATIBILITY_VERSION 10.0.0)
    if(WIN32 AND BUILD_SHARED_LIBS)
      set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_NAME libwebp)
      if(MSVC)
        set_target_properties(${target} PROPERTIES ARCHIVE_OUTPUT_NAME libwebp)
      endif()
    endif()
  endif()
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

# Selected pixel kernels and the hot codec stages are compiled for multiple
# instruction sets. Keep these objects out of LTO so ISA-specific instructions
# stay inside them.
function(_quickwebp_kernels target)
  set(units "")
  set(stages src/vp8l/write.c)
  if(NOT QUICKWEBP_NO_LOSSY)
    list(APPEND units src/vp8/convert.c src/vp8/analyze.c)
    list(APPEND stages src/vp8/write.c)
    if(NOT QUICKWEBP_NO_DECODE)
      list(APPEND units src/vp8/read_rgba.c)
      list(APPEND stages src/vp8/read.c)
    endif()
  endif()
  if(NOT QUICKWEBP_NO_DECODE)
    list(APPEND units src/vp8l/read_simd.c)
    list(APPEND stages src/vp8l/read.c)
  endif()
  if(NOT QUICKWEBP_NO_LOSSLESS)
    list(APPEND units src/vp8l/write_simd.c)
  endif()
  target_compile_definitions(${target} PRIVATE QUICKWEBP_X86_DISPATCH=1)
  foreach(level base sse41 avx2)
    set(kernel "${target}_pixels_${level}")
    add_library(${kernel} OBJECT ${units})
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

    # The larger inline-heavy readers and writers also benefit from
    # specializing a complete stage. Keep their symbols private and dispatch
    # once at the internal frame boundary, not inside the macroblock loops.
    set(stage "${target}_stages_${level}")
    add_library(${stage} OBJECT ${stages})
    set_target_properties(${stage} PROPERTIES C_EXTENSIONS OFF
      POSITION_INDEPENDENT_CODE ON INTERPROCEDURAL_OPTIMIZATION OFF)
    target_link_libraries(${stage} PRIVATE quickwebp_codec_flags)
    target_compile_definitions(${stage} PRIVATE QUICKWEBP_X86_DISPATCH=1
      qw_vp8_read=qw_vp8_read_${level} qw_vp8_check=qw_vp8_check_${level}
      qw_vp8_write=qw_vp8_write_${level} qw_vp8_hide=qw_vp8_hide_${level}
      qw_vp8_write_planes=qw_vp8_write_planes_${level}
      qw_vp8l_write=qw_vp8l_write_${level} qw_encode_mask=qw_encode_mask_${level}
      qw_vp8l_read=qw_vp8l_read_${level} qw_vp8l_check=qw_vp8l_check_${level}
      qw_vp8l_mask=qw_vp8l_mask_${level})
    foreach(feature LOSSLESS LOSSY DECODE THREADS)
      if(QUICKWEBP_NO_${feature})
        target_compile_definitions(${stage} PRIVATE QUICKWEBP_NO_${feature}=1)
      endif()
    endforeach()
    if(level STREQUAL "sse41")
      target_compile_options(${stage} PRIVATE ${_clang_option}-msse4.1)
    elseif(level STREQUAL "avx2")
      target_compile_options(${stage} PRIVATE ${_clang_option}-mavx2)
    endif()
    target_sources(${target} PRIVATE $<TARGET_OBJECTS:${stage}>)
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
  _quickwebp_library(${target})
  if(BUILD_SHARED_LIBS)
    _quickwebp_export_symbols(${target} "${_exports}")
  endif()
endfunction()

function(_quickwebp_export_symbols target _exports)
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
endfunction()

function(_quickwebp_animation name version major current compatibility)
  set(target webp${name})
  add_library(${target} src/animation/${name}.c ${ARGN})
  target_link_libraries(${target} PUBLIC webp PRIVATE $<BUILD_INTERFACE:quickwebp_codec_flags>)
  _quickwebp_library(${target})
  set_target_properties(${target} PROPERTIES OUTPUT_NAME ${target}
    VERSION ${version} SOVERSION ${major} MACHO_CURRENT_VERSION ${current}
    MACHO_COMPATIBILITY_VERSION ${compatibility})
  if(BUILD_SHARED_LIBS)
    if(WIN32)
      set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_NAME lib${target})
      if(MSVC)
        set_target_properties(${target} PROPERTIES ARCHIVE_OUTPUT_NAME lib${target})
      endif()
    elseif(APPLE)
      set_target_properties(${target} PROPERTIES INSTALL_RPATH "@loader_path")
    else()
      set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif()
    set(symbols "${QuickWebP_SOURCE_DIR}/src/animation/${name}.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${symbols}")
    file(STRINGS "${symbols}" lines)
    _quickwebp_exports_file(exports ${target})
    _quickwebp_export_symbols(${target} "${exports}")
  endif()
  add_library(WebP::${target} ALIAS ${target})
endfunction()
