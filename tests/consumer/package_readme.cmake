# Builds and runs the README: its CMake lines, its C++ program and its C program, copied as they are.
#   cmake -D SOURCE_DIR=<repository> -D WORK_DIR=<scratch> -P package_readme.cmake
# Compilers and generator come from the environment: CC, CXX, CMAKE_GENERATOR. FetchContent gets this
# checkout instead of the release that the lines name.
cmake_minimum_required(VERSION 3.25)

file(REMOVE_RECURSE "${WORK_DIR}")
file(READ "${SOURCE_DIR}/README.md" readme)

# Writes the README's ```<language> block to `file`, after the text in ARGN.
function(extract language file)
  string(REGEX MATCHALL "\n```${language}\n" fences "${readme}")
  list(LENGTH fences count)
  if(NOT count EQUAL 1)
    message(FATAL_ERROR "README.md has ${count} ${language} blocks: this test covers exactly one")
  endif()
  string(REGEX MATCH "\n```${language}\n([^`]*)```\n" _ "${readme}")
  file(WRITE "${WORK_DIR}/${file}" ${ARGN} "${CMAKE_MATCH_1}")
endfunction()

extract(cpp main.cpp)
extract(c main.c)
extract(cmake CMakeLists.txt "cmake_minimum_required(VERSION 3.25)\nproject(readme LANGUAGES C CXX)\n"
        "set(MPMC_BUILD_C_API ON)\nadd_executable(app main.cpp)\n")
file(APPEND "${WORK_DIR}/CMakeLists.txt"
     "add_executable(c_app main.c)\ntarget_link_libraries(c_app PRIVATE mpmc::c)\n")

function(run expected) # COMMAND... Prints exactly `expected`, or anything when that is ""
  if(expected)
    set(capture OUTPUT_VARIABLE output)
  endif()
  execute_process(COMMAND ${ARGN} ${capture} COMMAND_ERROR_IS_FATAL ANY)
  if(expected AND NOT output STREQUAL expected)
    message(FATAL_ERROR "${ARGN} printed '${output}', not '${expected}'")
  endif()
endfunction()

set(build "${WORK_DIR}/build")
run("" "${CMAKE_COMMAND}" -S "${WORK_DIR}" -B "${build}" -D CMAKE_BUILD_TYPE=Release
    -D "FETCHCONTENT_SOURCE_DIR_MPMC=${SOURCE_DIR}")
run("" "${CMAKE_COMMAND}" --build "${build}" --target app c_app)
run("job 0\njob 1\njob 2\n" "${build}/app")
run("job 42\n" "${build}/c_app")
