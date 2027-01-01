# C programs, one for each target of the C library: app_c, app_c_static, app_c_shared.
#   ROUTE      find_package, or add_subdirectory of MPMC_SOURCE
#   LIBRARIES  the targets to expect, without mpmc::. find_package has to report the others missing
cmake_minimum_required(VERSION 3.25)
project(mpmc_c_consumer LANGUAGES C) # a C host has no C++ compiler to offer
set(known c c_static c_shared)
if(NOT DEFINED LIBRARIES)
  set(LIBRARIES ${known})
endif()

if(ROUTE STREQUAL "add_subdirectory")
  enable_language(CXX) # here the library is compiled
  set(MPMC_BUILD_C_API ON)
  add_subdirectory("${MPMC_SOURCE}" mpmc)
else()
  set(CMAKE_NO_SYSTEM_FROM_IMPORTED ON)
  foreach(library IN LISTS known)
    unset(mpmc_FOUND)
    find_package(mpmc ${VERSION} CONFIG COMPONENTS ${library})
    if((library IN_LIST LIBRARIES AND NOT mpmc_FOUND) OR (NOT library IN_LIST LIBRARIES AND mpmc_FOUND))
      message(FATAL_ERROR "expected ${LIBRARIES}: find_package(mpmc COMPONENTS ${library}) set "
                          "mpmc_FOUND to '${mpmc_FOUND}'")
    endif()
  endforeach()
  find_package(mpmc ${VERSION} CONFIG REQUIRED) # who names no component gets the headers, and no error
endif()
if(NOT TARGET mpmc::mpmc)
  message(FATAL_ERROR "no mpmc::mpmc")
endif()

foreach(library IN LISTS known)
  if(TARGET mpmc::${library} AND library IN_LIST LIBRARIES)
    add_executable(app_${library} main.c)
    target_link_libraries(app_${library} PRIVATE mpmc::${library})
  elseif(TARGET mpmc::${library} OR library IN_LIST LIBRARIES)
    message(FATAL_ERROR "expected ${LIBRARIES}, and mpmc::${library} says otherwise")
  endif()
endforeach()
if(TARGET mpmc::c)
  get_target_property(type mpmc::c TYPE)
  if(NOT type STREQUAL "STATIC_LIBRARY" AND "c_static" IN_LIST LIBRARIES)
    message(FATAL_ERROR "mpmc::c is a ${type} although there is a static one")
  endif()
endif()

if(WIN32 AND TARGET app_c_shared) # no rpath there: a program finds a DLL in its own folder
  add_custom_command(
    TARGET app_c_shared POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_RUNTIME_DLLS:app_c_shared>
            $<TARGET_FILE_DIR:app_c_shared>
    COMMAND_EXPAND_LISTS)
endif()
