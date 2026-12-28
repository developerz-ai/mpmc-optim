# Shared by package_conan.cmake and package_vcpkg.cmake. Both do what a user of that package manager
# does, with the assets of a release, and take:
#   ASSETS    directory with the release assets
#   SOURCE    the source tarball: a file before the release, its public URL after it
#   VERSION   x.y.z
#   WORK_DIR  scratch directory, emptied first
foreach(var IN ITEMS ASSETS SOURCE VERSION WORK_DIR)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "pass -D ${var}=...")
  endif()
endforeach()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(run)
  execute_process(COMMAND ${ARGV} WORKING_DIRECTORY "${WORK_DIR}" COMMAND_ERROR_IS_FATAL ANY)
endfunction()

# Unpacks mpmc-<route>.tar.gz, whose top folder is ${WORK_DIR}/mpmc-<route>.
function(unpack route)
  file(ARCHIVE_EXTRACT INPUT "${ASSETS}/mpmc-${route}.tar.gz" DESTINATION "${WORK_DIR}")
endfunction()
