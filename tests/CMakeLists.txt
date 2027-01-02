include("${PROJECT_SOURCE_DIR}/cmake/MpmcTest.cmake")

# Each header alone in a translation unit, without exceptions or RTTI: a missing include or a stray
# throw fails the build here even when every test happens to include enough.
set(header_units)
foreach(header IN LISTS headers)
  file(RELATIVE_PATH name "${PROJECT_SOURCE_DIR}/include" "${header}")
  set(unit "${CMAKE_CURRENT_BINARY_DIR}/headers/${name}.cpp")
  file(CONFIGURE OUTPUT "${unit}" CONTENT "#include <${name}>\n")
  list(APPEND header_units "${unit}")
endforeach()
add_library(mpmc_header_check OBJECT ${header_units})
target_link_libraries(mpmc_header_check PRIVATE mpmc::mpmc mpmc_warnings)
target_compile_options(mpmc_header_check PRIVATE -fno-exceptions -fno-rtti)
set_target_properties(mpmc_header_check PROPERTIES CXX_CLANG_TIDY "") # the tests cover the headers
# A compiler on musl comes without the kernel's headers, and every other Linux hides that.
set(no_kernel_headers "${CMAKE_CURRENT_BINARY_DIR}/no_kernel_headers")
file(CONFIGURE OUTPUT "${no_kernel_headers}/linux/futex.h" CONTENT
     "#error \"mpmc: needs a package that g++ on Alpine does not install\"\n")
target_include_directories(mpmc_header_check BEFORE PRIVATE "${no_kernel_headers}")

set(test_dirs support unit compile-fail stress model sim memory fuzz consumer)
if(TARGET mpmc::c)
  # Only these tests compile C. Prefer the sibling of the C++ compiler: a sanitizer needs one
  # runtime. Without a sibling, CMake looks for a C compiler itself.
  if(NOT CMAKE_C_COMPILER AND NOT DEFINED ENV{CC})
    cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH compiler_dir)
    cmake_path(GET CMAKE_CXX_COMPILER FILENAME cxx_name)
    string(REPLACE "clang++" "clang" c_name "${cxx_name}")
    string(REPLACE "g++" "gcc" c_name "${c_name}")
    string(REPLACE "c++" "cc" c_name "${c_name}")
    if(NOT c_name STREQUAL cxx_name AND EXISTS "${compiler_dir}/${c_name}")
      set(CMAKE_C_COMPILER "${compiler_dir}/${c_name}")
    endif()
  endif()
  enable_language(C)
  list(APPEND test_dirs c_api)
endif()
foreach(dir IN LISTS test_dirs)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${dir}/CMakeLists.txt")
    add_subdirectory(${dir})
  endif()
endforeach()
