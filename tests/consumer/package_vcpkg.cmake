# cmake -D ASSETS=... -D SOURCE=... -D VERSION=... -D WORK_DIR=... -P package_vcpkg.cmake
cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/package_common.cmake")
# GitHub's runners name their copy VCPKG_INSTALLATION_ROOT.
find_program(VCPKG vcpkg REQUIRED HINTS ENV VCPKG_ROOT ENV VCPKG_INSTALLATION_ROOT)
file(REAL_PATH "${VCPKG}" root)
cmake_path(GET root PARENT_PATH root)
set(ENV{VCPKG_DISABLE_METRICS} 1)

unpack(vcpkg)
set(downloaded "${root}/downloads/mpmc-${VERSION}.tar.gz")
if(EXISTS "${SOURCE}")
  # Not published yet: vcpkg takes a file it already has. It still checks the hash.
  file(MAKE_DIRECTORY "${root}/downloads") # a fresh vcpkg has none
  file(COPY_FILE "${SOURCE}" "${downloaded}")
endif()

function(install port)
  run("${VCPKG}" install "${port}" --recurse --overlay-ports=mpmc-vcpkg --binarysource=clear
      "--vcpkg-root=${root}" "--x-install-root=${WORK_DIR}/installed"
      "--x-buildtrees-root=${WORK_DIR}/buildtrees" "--x-packages-root=${WORK_DIR}/packages")
endfunction()

function(build source) # PROGRAMS...
  run("${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/${source}" -B "${source}"
      "-DCMAKE_TOOLCHAIN_FILE=${root}/scripts/buildsystems/vcpkg.cmake"
      "-DVCPKG_INSTALLED_DIR=${WORK_DIR}/installed" -DCMAKE_BUILD_TYPE=Release
      -DROUTE=find_package "-DVERSION=${VERSION}")
  run("${CMAKE_COMMAND}" --build "${source}")
  foreach(program IN LISTS ARGN)
    run("${WORK_DIR}/${source}/${program}")
  endforeach()
endfunction()

install(mpmc)
build(cxx app)
install("mpmc[c]")
build(c app_c app_c_static app_c_shared)
file(REMOVE "${downloaded}")
