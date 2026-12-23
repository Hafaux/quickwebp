include(CMakePackageConfigHelpers)

install(TARGETS quickwebp EXPORT QuickWebPTargets
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT runtime
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT runtime
    NAMELINK_COMPONENT development
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT development)
install(FILES include/webp/quickwebp.h
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/webp" COMPONENT development)
install(FILES include/quickwebp/quickwebp.h
  DESTINATION "${_include_dir}" COMPONENT development)
if(TARGET quickwebp_cpu)
  install(TARGETS quickwebp_cpu
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT python)
endif()

set(_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/QuickWebP")
configure_package_config_file(cmake/QuickWebPConfig.cmake.in
  "${QuickWebP_BINARY_DIR}/QuickWebPConfig.cmake"
  INSTALL_DESTINATION "${_package_dir}")
# A consumer requesting a specific version needs that exact C interface.
write_basic_package_version_file(
  "${QuickWebP_BINARY_DIR}/QuickWebPConfigVersion.cmake"
  COMPATIBILITY ExactVersion)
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
