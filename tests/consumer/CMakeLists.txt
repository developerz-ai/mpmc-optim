# One test per documented way to consume the library. Each builds cxx/ or c/ from scratch, in its own
# directory under the build tree, with flags stricter than most users have.
set(routes add_subdirectory fetch_content find_package git_archive raw_include)
find_program(MPMC_PKG_CONFIG pkg-config)
if(MPMC_PKG_CONFIG)
  list(APPEND routes pkg_config)
endif()
if(TARGET mpmc::c)
  list(APPEND routes add_subdirectory_c find_package_c find_package_without_static
       find_package_without_shared find_package_without_c)
  if(MPMC_PKG_CONFIG)
    list(APPEND routes pkg_config_c)
  endif()
endif()

foreach(route IN LISTS routes)
  add_test(
    NAME consumer_${route}
    COMMAND
      "${CMAKE_COMMAND}"
      -D "ROUTE=${route}"
      -D "SOURCE_DIR=${PROJECT_SOURCE_DIR}"
      -D "INSTALL_FROM=${PROJECT_BINARY_DIR}"
      -D "WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/${route}"
      -D "VERSION=${PROJECT_VERSION}"
      -D "GENERATOR=${CMAKE_GENERATOR}"
      -D "CC=${CMAKE_C_COMPILER}"
      -D "CXX=${CMAKE_CXX_COMPILER}"
      -D "CXX_LAUNCHER=${CMAKE_CXX_COMPILER_LAUNCHER}"
      -D "CXX_FLAGS=${CMAKE_CXX_FLAGS} -fno-exceptions -fno-rtti -Wall -Wextra -Wpedantic -Wconversion -Werror"
      -D "PKG_CONFIG=${MPMC_PKG_CONFIG}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/run.cmake")
  set_tests_properties(consumer_${route} PROPERTIES LABELS consumer TIMEOUT 180)
endforeach()

# The code blocks of README.md, built and run as they are, and its install commands.
if(TARGET mpmc::c)
  add_test(
    NAME consumer_readme
    COMMAND
      "${CMAKE_COMMAND}" -E env "CC=${CMAKE_C_COMPILER}" "CXX=${CMAKE_CXX_COMPILER}"
      "CMAKE_GENERATOR=${CMAKE_GENERATOR}"
      "${CMAKE_COMMAND}"
      -D "SOURCE_DIR=${PROJECT_SOURCE_DIR}"
      -D "WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/readme"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/package_readme.cmake")
  add_test(
    NAME consumer_readme_install
    COMMAND
      "${CMAKE_COMMAND}" -E env "CC=${CMAKE_C_COMPILER}" "CXX=${CMAKE_CXX_COMPILER}"
      "CMAKE_GENERATOR=${CMAKE_GENERATOR}"
      "${CMAKE_COMMAND}"
      -D "SOURCE_DIR=${PROJECT_SOURCE_DIR}"
      -D "WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/readme_install"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/install_readme.cmake")
  set_tests_properties(consumer_readme consumer_readme_install PROPERTIES LABELS consumer TIMEOUT 180)
endif()
