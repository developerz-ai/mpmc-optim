include(CMakePackageConfigHelpers)

# Headers alone serve every architecture. The C libraries, when built, tie the package to one.
if(TARGET mpmc::c)
  set(config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/mpmc")
  set(arch_independent)
else()
  set(config_dir "${CMAKE_INSTALL_DATADIR}/cmake/mpmc")
  set(arch_independent ARCH_INDEPENDENT)
endif()

# src/CMakeLists.txt adds the C libraries to the same export set.
install(TARGETS mpmc EXPORT mpmcTargets FILE_SET HEADERS)
install(EXPORT mpmcTargets NAMESPACE mpmc:: FILE mpmcConfig.cmake DESTINATION "${config_dir}")

# Before 1.0 a minor release may break the API, so only the same 0.x satisfies a request.
if(PROJECT_VERSION_MAJOR EQUAL 0)
  set(compatibility SameMinorVersion)
else()
  set(compatibility SameMajorVersion)
endif()
write_basic_package_version_file("${PROJECT_BINARY_DIR}/mpmcConfigVersion.cmake"
                                 COMPATIBILITY ${compatibility} ${arch_independent})
install(FILES "${PROJECT_BINARY_DIR}/mpmcConfigVersion.cmake" DESTINATION "${config_dir}")

# mpmc.pc describes the headers only, so it is architecture-independent either way.
set(pkgconfig_dir "${CMAKE_INSTALL_DATADIR}/pkgconfig")
file(RELATIVE_PATH pc_prefix "${PROJECT_BINARY_DIR}/${pkgconfig_dir}" "${PROJECT_BINARY_DIR}")
string(REGEX REPLACE "/$" "" pc_prefix "${pc_prefix}")
if(IS_ABSOLUTE "${CMAKE_INSTALL_INCLUDEDIR}")
  set(pc_includedir "${CMAKE_INSTALL_INCLUDEDIR}")
else()
  set(pc_includedir "\${prefix}/${CMAKE_INSTALL_INCLUDEDIR}")
endif()
set(pc_libs)
if(WIN32)
  set(pc_libs -lsynchronization)
endif()
configure_file(cmake/mpmc.pc.in mpmc.pc @ONLY)
install(FILES "${PROJECT_BINARY_DIR}/mpmc.pc" DESTINATION "${pkgconfig_dir}")
