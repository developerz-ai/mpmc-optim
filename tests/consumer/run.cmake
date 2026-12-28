# Driver of the consumer tests. See CMakeLists.txt for the variables it expects.
cmake_minimum_required(VERSION 3.25)

function(run)
  execute_process(COMMAND ${ARGV} COMMAND_ERROR_IS_FATAL ANY)
endfunction()

# Configures and builds the consumer in `source`, then runs its programs.
function(build_consumer source) # PROGRAMS <name>... [CMake options]
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "PROGRAMS;OPTIONS")
  run("${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/${source}" -B "${WORK_DIR}/build"
      -G "${GENERATOR}" -D CMAKE_BUILD_TYPE=Release ${arg_OPTIONS})
  run("${CMAKE_COMMAND}" --build "${WORK_DIR}/build")
  foreach(program IN LISTS arg_PROGRAMS)
    run("${WORK_DIR}/build/${program}")
  endforeach()
endfunction()

function(build_cxx route version)
  build_consumer(cxx PROGRAMS app OPTIONS
                 "-DCMAKE_CXX_COMPILER=${CXX}" "-DCMAKE_CXX_COMPILER_LAUNCHER=${CXX_LAUNCHER}"
                 "-DCMAKE_CXX_FLAGS=${CXX_FLAGS}" "-DROUTE=${route}" "-DVERSION=${version}" ${ARGN})
endfunction()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(prefix "${WORK_DIR}/prefix")
if(ROUTE MATCHES "^(find_package|find_package_c|pkg_config)$")
  run("${CMAKE_COMMAND}" --install "${INSTALL_FROM}" --prefix "${prefix}")
endif()

if(ROUTE STREQUAL "add_subdirectory" OR ROUTE STREQUAL "fetch_content")
  build_cxx(${ROUTE} ${VERSION} "-DMPMC_SOURCE=${SOURCE_DIR}")

elseif(ROUTE STREQUAL "find_package")
  build_cxx(find_package ${VERSION} "-DCMAKE_PREFIX_PATH=${prefix}")

elseif(ROUTE STREQUAL "find_package_c")
  build_consumer(c PROGRAMS app app_shared OPTIONS
                 "-DCMAKE_C_COMPILER=${CC}" "-DCMAKE_PREFIX_PATH=${prefix}" "-DVERSION=${VERSION}"
                 "-DCMAKE_C_FLAGS=-std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror")

elseif(ROUTE STREQUAL "pkg_config")
  set(ENV{PKG_CONFIG_PATH} "${prefix}/share/pkgconfig")
  execute_process(COMMAND "${PKG_CONFIG}" --cflags --libs "mpmc = ${VERSION}"
                  OUTPUT_VARIABLE flags OUTPUT_STRIP_TRAILING_WHITESPACE
                  COMMAND_ERROR_IS_FATAL ANY)
  separate_arguments(flags UNIX_COMMAND "${CXX_FLAGS} ${flags}")
  run("${CXX}" -std=c++23 ${flags} "${CMAKE_CURRENT_LIST_DIR}/cxx/main.cpp" -o "${WORK_DIR}/app")
  run("${WORK_DIR}/app")

elseif(ROUTE STREQUAL "git_archive")
  # A source tarball has no .git, so the version must survive inside it. A throwaway repository
  # with a tag stands in for GitHub.
  find_program(GIT git REQUIRED)
  foreach(var IN ITEMS GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE)
    unset(ENV{${var}}) # set inside a git hook, and they would redirect the commit and the tag below
  endforeach()
  set(repo "${WORK_DIR}/repo")
  file(COPY "${SOURCE_DIR}/CMakeLists.txt" "${SOURCE_DIR}/.gitattributes" "${SOURCE_DIR}/cmake"
            "${SOURCE_DIR}/include" DESTINATION "${repo}")
  set(git "${GIT}" -C "${repo}" -c user.name=test -c user.email=test@localhost
          -c commit.gpgSign=false -c tag.gpgSign=false)
  run(${git} init --quiet)
  run(${git} add .)
  run(${git} commit --quiet -m test)
  run(${git} tag v12.34.56)
  run(${git} archive --prefix=mpmc/ -o "${WORK_DIR}/mpmc.tar.gz" HEAD)
  file(REMOVE_RECURSE "${repo}")
  build_cxx(tarball 12.34.56 "-DMPMC_SOURCE=${WORK_DIR}/mpmc.tar.gz")

else()
  message(FATAL_ERROR "unknown route '${ROUTE}'")
endif()
