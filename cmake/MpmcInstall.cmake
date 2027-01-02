include(CMakePackageConfigHelpers)

# Headers alone serve every architecture. The C libraries, when built, tie the package to one.
if(TARGET mpmc::c)
  set(config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/mpmc")
  set(arch_independent)
else()
  set(config_dir "${CMAKE_INSTALL_DATADIR}/cmake/mpmc")
  set(arch_independent ARCH_INDEPENDENT)
endif()

# One export set per library, so that each can be shipped without the others. mpmcConfig.cmake loads
# what is there. src/CMakeLists.txt puts the C libraries into theirs.
install(TARGETS mpmc EXPORT mpmcTargets FILE_SET HEADERS)
set(export_sets mpmcTargets)
if(TARGET mpmc::c)
  list(APPEND export_sets mpmcCStaticTargets mpmcCSharedTargets)
endif()
foreach(export_set IN LISTS export_sets)
  install(EXPORT ${export_set} NAMESPACE mpmc:: DESTINATION "${config_dir}")
endforeach()

configure_package_config_file(
  cmake/mpmcConfig.cmake.in "${PROJECT_BINARY_DIR}/mpmcConfig.cmake"
  INSTALL_DESTINATION "${config_dir}" NO_SET_AND_CHECK_MACRO)
write_basic_package_version_file("${PROJECT_BINARY_DIR}/mpmcConfigVersion.cmake"
                                 COMPATIBILITY SameMajorVersion ${arch_independent})
install(FILES "${PROJECT_BINARY_DIR}/mpmcConfig.cmake" "${PROJECT_BINARY_DIR}/mpmcConfigVersion.cmake"
        DESTINATION "${config_dir}")

# pkg-config. Each file finds the prefix from where it lies, so the tree can be moved.
function(mpmc_install_pc name dir)
  file(RELATIVE_PATH pc_prefix "${PROJECT_BINARY_DIR}/${dir}" "${PROJECT_BINARY_DIR}")
  string(REGEX REPLACE "/$" "" pc_prefix "${pc_prefix}")
  foreach(what IN ITEMS INCLUDEDIR LIBDIR)
    string(TOLOWER "pc_${what}" variable)
    if(IS_ABSOLUTE "${CMAKE_INSTALL_${what}}")
      set(${variable} "${CMAKE_INSTALL_${what}}")
    else()
      set(${variable} "\${prefix}/${CMAKE_INSTALL_${what}}")
    endif()
  endforeach()
  configure_file("cmake/${name}.in" "${name}" @ONLY)
  install(FILES "${PROJECT_BINARY_DIR}/${name}" DESTINATION "${dir}")
endfunction()

set(pc_libs)
if(WIN32)
  set(pc_libs -lsynchronization)
endif()
# The headers only, so it is architecture-independent either way.
mpmc_install_pc(mpmc.pc "${CMAKE_INSTALL_DATADIR}/pkgconfig")

if(TARGET mpmc::c)
  # What a program needs beside the static library. Linux: only what every C program is linked with.
  set(pc_libs_private ${pc_libs})
  if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(pc_libs_private -lc++) # parking on a mutex, where the system has nothing better: detail/park.hpp
  endif()
  mpmc_install_pc(mpmc-c.pc "${CMAKE_INSTALL_LIBDIR}/pkgconfig")
endif()
