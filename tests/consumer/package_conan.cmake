# cmake -D ASSETS=... -D SOURCE=... -D VERSION=... -D WORK_DIR=... -P package_conan.cmake
cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/package_common.cmake")
find_program(CONAN conan REQUIRED)
set(ENV{CONAN_HOME} "${WORK_DIR}/home") # not the user's cache

unpack(conan)
if(EXISTS "${SOURCE}")
  # Not published yet: the recipe finds the tarball here instead. It still checks the hash.
  set(data "${WORK_DIR}/mpmc-conan/conandata.yml")
  file(READ "${data}" text)
  string(REGEX REPLACE "url: \"[^\"]*\"" "url: \"file://${SOURCE}\"" text "${text}")
  file(WRITE "${data}" "${text}")
endif()

run("${CONAN}" profile detect)
# `create` ends by building and running test_package against the new package.
foreach(options IN ITEMS "header_only=True" "header_only=False" "header_only=False;shared=True")
  list(TRANSFORM options PREPEND "--options=mpmc/*:")
  run("${CONAN}" create mpmc-conan --build=missing --settings=compiler.cppstd=23 ${options})
endforeach()
run("${CONAN}" list "mpmc/${VERSION}")
