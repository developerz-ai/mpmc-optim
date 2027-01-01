# Driver of the consumer tests. See CMakeLists.txt for the variables it expects.
cmake_minimum_required(VERSION 3.25)

function(run)
  execute_process(COMMAND ${ARGV} COMMAND_ERROR_IS_FATAL ANY)
endfunction()

# Configures and builds the consumer in `source`, c or cxx, then runs its programs.
function(build_consumer source) # PROGRAMS <name>... [CMake options]
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "PROGRAMS;OPTIONS")
  run("${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/${source}" -B "${WORK_DIR}/${source}"
      -G "${GENERATOR}" -D CMAKE_BUILD_TYPE=Release ${arg_OPTIONS})
  run("${CMAKE_COMMAND}" --build "${WORK_DIR}/${source}")
  foreach(program IN LISTS arg_PROGRAMS)
    run("${WORK_DIR}/${source}/${program}")
  endforeach()
endfunction()

function(build_cxx route version)
  build_consumer(cxx PROGRAMS app OPTIONS
                 "-DCMAKE_CXX_COMPILER=${CXX}" "-DCMAKE_CXX_COMPILER_LAUNCHER=${CXX_LAUNCHER}"
                 "-DCMAKE_CXX_FLAGS=${CXX_FLAGS}" "-DROUTE=${route}" "-DVERSION=${version}" ${ARGN})
endfunction()

set(c_flags "-std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror")
function(build_c route libraries)
  list(TRANSFORM libraries PREPEND app_ OUTPUT_VARIABLE programs)
  string(REPLACE ";" "\\;" libraries "${libraries}")
  build_consumer(c PROGRAMS ${programs} OPTIONS
                 "-DCMAKE_C_COMPILER=${CC}" "-DCMAKE_C_FLAGS=${c_flags}" "-DROUTE=${route}"
                 "-DLIBRARIES=${libraries}" ${ARGN})
endfunction()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(prefix "${WORK_DIR}/prefix")
if(ROUTE MATCHES "^(find_package|pkg_config)")
  # Moved afterwards: nothing in an installation may know where it was put first.
  run("${CMAKE_COMMAND}" --install "${INSTALL_FROM}" --prefix "${WORK_DIR}/first")
  file(RENAME "${WORK_DIR}/first" "${prefix}")
endif()

# Takes the files of one library out of the installation, as a distribution does that has them in
# another package.
function(ship_without library) # Static or Shared
  set(names_Static libmpmc.a mpmc_static.lib)
  set(names_Shared libmpmc.so* libmpmc*.dylib mpmc.dll mpmc.lib)
  set(names ${names_${library}} mpmcC${library}Targets*.cmake)
  list(TRANSFORM names PREPEND "${prefix}/*/")
  file(GLOB_RECURSE files ${names})
  list(LENGTH files count)
  if(count LESS 3)
    message(FATAL_ERROR "the ${library} library should have more files than: ${files}")
  endif()
  file(REMOVE ${files})
endfunction()

# Runs pkg-config with the .pc files of the installation.
function(pkg_config variable)
  file(GLOB_RECURSE files "${prefix}/*.pc")
  list(TRANSFORM files REPLACE "/[^/]*$" "")
  list(JOIN files ":" path)
  set(ENV{PKG_CONFIG_LIBDIR} "${path}") # nothing that the machine has installed
  execute_process(COMMAND "${PKG_CONFIG}" ${ARGN} OUTPUT_VARIABLE output
                  OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  separate_arguments(output UNIX_COMMAND "${output}")
  set(${variable} ${output} PARENT_SCOPE)
endfunction()

if(ROUTE STREQUAL "add_subdirectory" OR ROUTE STREQUAL "fetch_content")
  build_cxx(${ROUTE} ${VERSION} "-DMPMC_SOURCE=${SOURCE_DIR}")

elseif(ROUTE STREQUAL "add_subdirectory_c")
  build_c(add_subdirectory "c;c_static;c_shared" "-DMPMC_SOURCE=${SOURCE_DIR}"
          "-DCMAKE_CXX_COMPILER=${CXX}" "-DCMAKE_CXX_COMPILER_LAUNCHER=${CXX_LAUNCHER}")

elseif(ROUTE STREQUAL "raw_include")
  # A checkout without CMake has no version.hpp. Everything else has to work.
  separate_arguments(flags UNIX_COMMAND "${CXX_FLAGS}")
  run("${CXX}" -std=c++23 ${flags} "-I${SOURCE_DIR}/include"
      "${CMAKE_CURRENT_LIST_DIR}/cxx/main.cpp" -o "${WORK_DIR}/app")
  run("${WORK_DIR}/app")

elseif(ROUTE STREQUAL "find_package")
  build_cxx(find_package ${VERSION} "-DCMAKE_PREFIX_PATH=${prefix}")

elseif(ROUTE STREQUAL "find_package_c")
  build_c(find_package "c;c_static;c_shared" "-DCMAKE_PREFIX_PATH=${prefix}" "-DVERSION=${VERSION}")

elseif(ROUTE STREQUAL "find_package_without_static")
  ship_without(Static)
  build_c(find_package "c;c_shared" "-DCMAKE_PREFIX_PATH=${prefix}" "-DVERSION=${VERSION}")

elseif(ROUTE STREQUAL "find_package_without_shared")
  ship_without(Shared)
  build_c(find_package "c;c_static" "-DCMAKE_PREFIX_PATH=${prefix}" "-DVERSION=${VERSION}")

elseif(ROUTE STREQUAL "find_package_without_c")
  ship_without(Static)
  ship_without(Shared)
  build_cxx(find_package ${VERSION} "-DCMAKE_PREFIX_PATH=${prefix}")
  # Nothing to build: the project checks what find_package says.
  build_consumer(c PROGRAMS OPTIONS "-DCMAKE_C_COMPILER=${CC}" "-DROUTE=find_package" "-DLIBRARIES="
                 "-DCMAKE_PREFIX_PATH=${prefix}" "-DVERSION=${VERSION}")

elseif(ROUTE STREQUAL "pkg_config")
  pkg_config(flags --cflags --libs "mpmc = ${VERSION}")
  separate_arguments(strict UNIX_COMMAND "${CXX_FLAGS}")
  run("${CXX}" -std=c++23 ${strict} ${flags} "${CMAKE_CURRENT_LIST_DIR}/cxx/main.cpp"
      -o "${WORK_DIR}/app")
  run("${WORK_DIR}/app")

elseif(ROUTE STREQUAL "pkg_config_c")
  separate_arguments(strict UNIX_COMMAND "${c_flags}")
  set(program "${CMAKE_CURRENT_LIST_DIR}/c/main.c")
  pkg_config(libdir --variable=libdir mpmc-c)
  pkg_config(flags --cflags --libs "mpmc-c = ${VERSION}")
  run("${CC}" ${strict} "${program}" ${flags} "-Wl,-rpath,${libdir}" -o "${WORK_DIR}/shared")
  run("${WORK_DIR}/shared")
  ship_without(Shared)
  pkg_config(flags --cflags --libs --static mpmc-c)
  run("${CC}" ${strict} "${program}" ${flags} -o "${WORK_DIR}/static")
  run("${WORK_DIR}/static")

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
