# The library behind mpmc.h: mpmc::c_static, mpmc::c_shared, and mpmc::c for a program that takes either.
# Compiled twice, because the static one hides its symbols: a plugin that embeds it must not clash with
# another copy.
add_library(mpmc_c STATIC mpmc_c.cpp)
add_library(mpmc_c_shared SHARED mpmc_c.cpp)
add_library(mpmc::c_static ALIAS mpmc_c)
add_library(mpmc::c_shared ALIAS mpmc_c_shared)
add_library(mpmc::c ALIAS mpmc_c) # an installed package decides by what is there: mpmcConfig.cmake.in

set_target_properties(mpmc_c PROPERTIES EXPORT_NAME c_static)
# The soname is 1 for good: from 1.0 on mpmc.h only grows. Also in a build before the tag v1.0.0, which
# calls itself 0.2.0: what it has is the ABI of 1.0, and not the one that libmpmc.so.0.2 stood for. Its
# file is libmpmc.so.0.2.0, so beside a release ldconfig points libmpmc.so.1 to the release.
set_target_properties(
  mpmc_c_shared
  PROPERTIES EXPORT_NAME c_shared
             DEFINE_SYMBOL MPMC_C_EXPORTS
             VERSION ${PROJECT_VERSION}
             SOVERSION 1)
set_target_properties(mpmc_c mpmc_c_shared PROPERTIES OUTPUT_NAME mpmc)
if(WIN32)
  set_target_properties(mpmc_c PROPERTIES OUTPUT_NAME mpmc_static) # mpmc.lib belongs to mpmc.dll
endif()
if(MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
  # The Visual C++ runtime inside the DLL, for the reason of -nostdlib++ below: a host in another
  # language may not have it. The static library has to match its program, so it keeps the default.
  set_target_properties(mpmc_c_shared PROPERTIES MSVC_RUNTIME_LIBRARY
                                                 "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

foreach(library IN ITEMS mpmc_c mpmc_c_shared)
  target_sources(${library} PUBLIC FILE_SET HEADERS BASE_DIRS "${PROJECT_SOURCE_DIR}/include"
                                   FILES "${PROJECT_SOURCE_DIR}/include/mpmc/mpmc.h")
  target_link_libraries(${library} PRIVATE $<BUILD_INTERFACE:mpmc::mpmc>
                                           $<$<PLATFORM_ID:Windows>:synchronization>)
  if(TARGET mpmc_warnings)
    target_link_libraries(${library} PRIVATE $<BUILD_INTERFACE:mpmc_warnings>)
  endif()
  set_target_properties(
    ${library} PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_EXTENSIONS OFF
                          CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
  if(NOT MSVC)
    # Standard library assertions, on by default in some distributions and in libstdc++ at -O0, call
    # into the C++ runtime library, which this library does without.
    target_compile_options(
      ${library} PRIVATE -fno-exceptions -fno-rtti -U_GLIBCXX_ASSERTIONS -D_GLIBCXX_NO_ASSERTIONS
                         -U_LIBCPP_HARDENING_MODE)
  endif()
endforeach()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # --no-undefined-version: a name in the map that no function has is an error, not a silent nothing.
  set(exports "${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
  target_link_options(mpmc_c_shared PRIVATE -nostdlib++ -static-libgcc
                      "LINKER:--version-script=${exports},--no-undefined-version")
  set_target_properties(mpmc_c_shared PROPERTIES LINK_DEPENDS "${exports}")
elseif(APPLE)
  target_link_options(mpmc_c_shared PRIVATE "LINKER:-exported_symbol,_mpmc_*")
endif()

if(MPMC_INSTALL)
  # An export set each: a distribution that ships one library leaves out the files of the other.
  install(TARGETS mpmc_c EXPORT mpmcCStaticTargets FILE_SET HEADERS)
  install(TARGETS mpmc_c_shared EXPORT mpmcCSharedTargets FILE_SET HEADERS)
endif()
