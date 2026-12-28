cmake_minimum_required(VERSION 3.25)
project(mpmc_c_consumer LANGUAGES C) # a C host has no C++ compiler to offer
set(CMAKE_NO_SYSTEM_FROM_IMPORTED ON)
find_package(mpmc ${VERSION} CONFIG REQUIRED)

add_executable(app main.c)
target_link_libraries(app PRIVATE mpmc::c)
add_executable(app_shared main.c)
target_link_libraries(app_shared PRIVATE mpmc::c_shared)
