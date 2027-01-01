cmake_minimum_required(VERSION 3.25)
project(test_package LANGUAGES C CXX)
find_package(mpmc CONFIG REQUIRED)

add_executable(cxx main.cpp)
target_link_libraries(cxx PRIVATE mpmc::mpmc)

if(TARGET mpmc::c)
  add_executable(c main.c)
  target_link_libraries(c PRIVATE mpmc::c)
  if(NOT TARGET mpmc::c_static AND NOT TARGET mpmc::c_shared)
    message(FATAL_ERROR "mpmc::c does not say which library it is")
  endif()
endif()
