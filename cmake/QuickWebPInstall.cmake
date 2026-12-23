include(CMakePackageConfigHelpers)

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
