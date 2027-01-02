# Runs the install commands of README.md as they are, in a source tree as a release unpacks it: nothing
# configured, nothing built, no .git. Each has to leave a package that find_package finds.
#   cmake -D SOURCE_DIR=<repository> -D WORK_DIR=<scratch> -P install_readme.cmake
# Compilers and generator come from the environment: CC, CXX, CMAKE_GENERATOR.
cmake_minimum_required(VERSION 3.25)

file(REMOVE_RECURSE "${WORK_DIR}")
foreach(part IN ITEMS CMakeLists.txt cmake include src tests examples)
  file(COPY "${SOURCE_DIR}/${part}" DESTINATION "${WORK_DIR}/mpmc")
endforeach()

# sudo stands for the right to write to the prefix: DESTDIR gives that here.
file(WRITE "${WORK_DIR}/bin/sudo" "#!/bin/sh\nexec \"$@\"\n")
file(CHMOD "${WORK_DIR}/bin/sudo" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
set(ENV{PATH} "${WORK_DIR}/bin:$ENV{PATH}")
unset(ENV{CMAKE_INSTALL_PREFIX})
set(ENV{CMAKE_BUILD_TYPE} Debug) # compiles in a third of the time

# With the languages of the project that looks for it, and the target it needs.
set(package_languages CXX C)
set(package_targets mpmc::mpmc mpmc::c)

file(STRINGS "${SOURCE_DIR}/README.md" commands REGEX "^cmake .*--install")
list(LENGTH commands count)
if(NOT count EQUAL 2)
  message(FATAL_ERROR "README.md has ${count} install commands. This test knows two: for C++, for C")
endif()
foreach(command language target IN ZIP_LISTS commands package_languages package_targets)
  message(STATUS "${command}")
  set(root "${WORK_DIR}/${language}")
  set(ENV{DESTDIR} "${root}")
  execute_process(COMMAND sh -c "${command}" WORKING_DIRECTORY "${WORK_DIR}/mpmc"
                  OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
  file(WRITE "${root}/find/CMakeLists.txt"
       "cmake_minimum_required(VERSION 3.25)\nproject(find LANGUAGES ${language})\n"
       "find_package(mpmc CONFIG REQUIRED)\nif(NOT TARGET ${target})\n"
       "  message(FATAL_ERROR \"no ${target}\")\nendif()\n")
  file(GLOB_RECURSE config "${root}/*/mpmcConfig.cmake")
  cmake_path(GET config PARENT_PATH mpmc_dir)
  execute_process(COMMAND "${CMAKE_COMMAND}" -S "${root}/find" -B "${root}/find/build"
                          -D "mpmc_DIR=${mpmc_dir}"
                  OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
endforeach()
