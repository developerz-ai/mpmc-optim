# Reads the symbol tables of the two libraries. Expects HEADER, STATIC, SHARED, NM and, on ELF
# systems, READELF.
#   - The shared library exports the functions mpmc.h declares, and nothing else.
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
if(count LESS 21)
  message(FATAL_ERROR "found only ${count} functions in ${HEADER}: ${declared}")
endif()

if(READELF)
  read_output(exports "${NM}" -P -D --defined-only "${SHARED}")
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
  if(NOT dynamic MATCHES "SONAME[^\n]*\\[${SONAME}\\]")
    message(FATAL_ERROR "the soname is not ${SONAME}:\n${dynamic}")
  endif()
  read_output(relocations "${READELF}" -rW "${SHARED}")
  if(relocations MATCHES "[^\n]* mpmc_[a-z_]+[^\n]*")
    message(FATAL_ERROR "the shared library is bound to its own exports at load time, and maybe to "
                        "those of another version of it: ${CMAKE_MATCH_0}")
  endif()
  read_output(symbols "${READELF}" -sW "${STATIC}")
  foreach(name IN LISTS declared)
    if(NOT symbols MATCHES "GLOBAL +HIDDEN +[0-9]+ ${name}\n")
      message(FATAL_ERROR "${name} is not a hidden symbol of the static library")
    endif()
  endforeach()
endif()
