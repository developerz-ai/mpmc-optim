cmake_minimum_required(VERSION 3.25)
project(mpmc_c_consumer LANGUAGES C) # a C host has no C++ compiler to offer
set(CMAKE_NO_SYSTEM_FROM_IMPORTED ON)
find_package(mpmc ${VERSION} CONFIG REQUIRED)

add_executable(app main.c)
target_link_libraries(app PRIVATE mpmc::c)
add_executable(app_shared main.c)
target_link_libraries(app_shared PRIVATE mpmc::c_shared)
if(WIN32) # no rpath there: a program finds a DLL in its own folder
  add_custom_command(
    TARGET app_shared POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_RUNTIME_DLLS:app_shared>
            $<TARGET_FILE_DIR:app_shared>
    COMMAND_EXPAND_LISTS)
endif()
