# The library behind mpmc.h: mpmc::c is static, mpmc::c_shared is shared. Compiled twice, because the
# static one hides its symbols: a plugin that embeds it must not clash with another copy.
add_library(mpmc_c STATIC mpmc_c.cpp)
add_library(mpmc_c_shared SHARED mpmc_c.cpp)
add_library(mpmc::c ALIAS mpmc_c)
add_library(mpmc::c_shared ALIAS mpmc_c_shared)

# Before 1.0 each minor version may break the ABI. From 1.0 on mpmc.h only grows: 1, for good.
set(mpmc_c_soversion 1)
if(PROJECT_VERSION VERSION_LESS 1.0)
  set(mpmc_c_soversion ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR})
endif()

set_target_properties(mpmc_c PROPERTIES EXPORT_NAME c)
set_target_properties(
  mpmc_c_shared
  PROPERTIES EXPORT_NAME c_shared
             DEFINE_SYMBOL MPMC_C_EXPORTS
             VERSION ${PROJECT_VERSION}
             SOVERSION ${mpmc_c_soversion})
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
  target_link_options(mpmc_c_shared PRIVATE -nostdlib++ -static-libgcc
                      "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
  set_target_properties(mpmc_c_shared PROPERTIES LINK_DEPENDS
                                                 "${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
elseif(APPLE)
  target_link_options(mpmc_c_shared PRIVATE "LINKER:-exported_symbol,_mpmc_*")
endif()

if(MPMC_INSTALL)
  install(TARGETS mpmc_c mpmc_c_shared EXPORT mpmcTargets FILE_SET HEADERS)
endif()
