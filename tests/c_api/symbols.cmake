# Reads the symbol tables of the two libraries. Expects HEADER, MAP, STATIC, SHARED, NM and, on ELF
# systems, READELF.
#   - src/exports.map lists the functions mpmc.h declares, each in one version, and nothing else.
#   - The shared library exports these functions, on ELF under their versions, and its name is the one
#     mpmc.h promises. Which function belongs to which version: two_versions_test.c.
#   - It never calls one of them through the dynamic linker, which in a process with two versions of
#     the library may bind the call to the other one.
#   - The static library defines the same functions, all hidden.
#   - On Linux neither needs a C++ runtime library. On macOS that library is part of the system.
cmake_minimum_required(VERSION 3.25)

function(read_output variable)
  execute_process(COMMAND ${ARGN} OUTPUT_VARIABLE output COMMAND_ERROR_IS_FATAL ANY)
  set(${variable} "${output}" PARENT_SCOPE)
endfunction()

if(READELF)
  set(prefix "")
else()
  set(prefix "_") # macOS puts it before every C name
endif()

# The names in `nm -P` output, whose lines are "name type value size".
function(symbol_names variable output)
  string(REGEX MATCHALL "[^\n]+" lines "${output}")
  set(names)
  foreach(line IN LISTS lines)
    if(line MATCHES "^${prefix}([A-Za-z_][^ ]*) [A-Za-z]")
      string(REGEX REPLACE "@.*" "" name "${CMAKE_MATCH_1}")
      list(APPEND names "${name}")
    endif()
  endforeach()
  list(SORT names)
  set(${variable} "${names}" PARENT_SCOPE)
endfunction()

file(READ "${HEADER}" text)
string(REGEX MATCHALL "MPMC_API [^(\n]*[ *]mpmc_[a-z_]+\\(" declarations "${text}")
list(TRANSFORM declarations REPLACE ".*[ *](mpmc_[a-z_]+)\\(" "\\1" OUTPUT_VARIABLE declared)
list(SORT declared)
list(LENGTH declared count)
if(count LESS 26)
  message(FATAL_ERROR "found only ${count} functions in ${HEADER}: ${declared}")
endif()

file(READ "${MAP}" text)
string(REGEX MATCHALL "\n +mpmc_[a-z_]+" listed "${text}") # in the comment there is a * before it
list(TRANSFORM listed REPLACE "[^a-z_]" "")
list(SORT listed)
if(NOT listed STREQUAL declared)
  message(FATAL_ERROR "exports.map lists: ${listed}\nmpmc.h declares: ${declared}")
endif()

if(READELF)
  read_output(exports "${NM}" -P -D --defined-only "${SHARED}")
  # GNU ld makes a symbol of the version itself: "MPMC_1.0 A 0".
  string(REGEX REPLACE "(^|\n)MPMC_[0-9.]+(@@MPMC_[0-9.]+)? A[^\n]*" "" exports "${exports}")
  string(REGEX MATCHALL "mpmc_[a-z_]+@@MPMC_[0-9]+\\.[0-9]+ " versioned "${exports}")
  list(LENGTH versioned with_version)
  if(NOT with_version EQUAL count)
    message(FATAL_ERROR "${with_version} of ${count} functions have a version:\n${exports}")
  endif()
else()
  read_output(exports "${NM}" -P -gU "${SHARED}")
endif()
symbol_names(exported "${exports}")
if(NOT exported STREQUAL declared)
  message(FATAL_ERROR "exported: ${exported}\ndeclared: ${declared}")
endif()

if(READELF)
  foreach(library IN ITEMS "${STATIC}" "${SHARED}")
    read_output(undefined "${NM}" -P -u "${library}")
    symbol_names(needed "${undefined}")
    list(FILTER needed INCLUDE REGEX "^(_Z|__cxa_(throw|begin|guard|rethrow|alloc)|__gxx_)")
    if(needed)
      message(FATAL_ERROR "${library} needs the C++ runtime library: ${needed}")
    endif()
  endforeach()
  read_output(dynamic "${READELF}" -dW "${SHARED}")
  if(dynamic MATCHES "NEEDED[^\n]*(stdc\\+\\+|libc\\+\\+|libgcc)")
    message(FATAL_ERROR "the shared library is linked to a compiler's runtime library:\n${dynamic}")
  endif()
  if(NOT dynamic MATCHES "SONAME[^\n]*\\[libmpmc\\.so\\.1\\]")
    message(FATAL_ERROR "the soname is not libmpmc.so.1:\n${dynamic}")
  endif()
  read_output(relocations "${READELF}" -rW "${SHARED}")
  if(relocations MATCHES "[^\n]* mpmc_[a-z_]+[^\n]*")
    message(FATAL_ERROR "the shared library is bound to its own exports at load time, and maybe to "
                        "those of another version of it: ${CMAKE_MATCH_0}")
  endif()
  read_output(symbols "${READELF}" -sW "${STATIC}")
  foreach(name IN LISTS declared)
    # On POWER there is a column more: [<localentry>: 8].
    if(NOT symbols MATCHES "GLOBAL +HIDDEN +(\\[[^]]*\\] +)?[0-9]+ ${name}\n")
      message(FATAL_ERROR "${name} is not a hidden symbol of the static library")
    endif()
  endforeach()
endif()
