include(CMakePackageConfigHelpers)

install(TARGETS webp webpmux webpdemux EXPORT WebPTargets
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT runtime
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT runtime
    NAMELINK_COMPONENT development
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT development)
install(DIRECTORY include/webp DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT development)
install(FILES "${_webp_dir}/NOTICE" DESTINATION "${CMAKE_INSTALL_DOCDIR}"
  RENAME libwebp-NOTICE COMPONENT runtime)
if(TARGET quickwebp_cpu)
  install(TARGETS quickwebp_cpu
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT python)
endif()

set(_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/WebP")
set(_private_libs "")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(_private_libs "-lm")
  if(_thread_dependency)
    string(APPEND _private_libs " -pthread")
  endif()
endif()
configure_package_config_file(cmake/WebPConfig.cmake.in WebPConfig.cmake
  INSTALL_DESTINATION "${_package_dir}" PATH_VARS CMAKE_INSTALL_INCLUDEDIR)
write_basic_package_version_file(WebPConfigVersion.cmake VERSION 1.6.0 COMPATIBILITY SameMajorVersion)
install(EXPORT WebPTargets NAMESPACE WebP:: DESTINATION "${_package_dir}" COMPONENT development)
install(FILES "${QuickWebP_BINARY_DIR}/WebPConfig.cmake"
  "${QuickWebP_BINARY_DIR}/WebPConfigVersion.cmake" DESTINATION "${_package_dir}" COMPONENT development)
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
foreach(_lib webp webpmux webpdemux)
  if(NOT _lib STREQUAL "webp")
    set(_requires "Requires.private: libwebp >= 1.6.0")
    set(_private_libs "")
  endif()
  configure_file(cmake/libwebp.pc.in lib${_lib}.pc @ONLY)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/lib${_lib}.pc"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig" COMPONENT development)
endforeach()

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
