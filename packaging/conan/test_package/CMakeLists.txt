cmake_minimum_required(VERSION 3.25)
project(test_package LANGUAGES C CXX)
find_package(mpmc CONFIG REQUIRED)

add_executable(cxx main.cpp)
target_link_libraries(cxx PRIVATE mpmc::mpmc)

foreach(library IN ITEMS mpmc::c mpmc::c_shared)
  if(TARGET ${library})
    add_executable(c main.c)
    target_link_libraries(c PRIVATE ${library})
  endif()
endforeach()
