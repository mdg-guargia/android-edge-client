cmake_minimum_required(VERSION 3.16)
project(gateway CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_path(HIREDIS_INCLUDE hiredis/hiredis.h REQUIRED)
find_library(HIREDIS_LIB hiredis REQUIRED)

add_executable(gateway src/main.cpp)
target_include_directories(gateway PRIVATE ${HIREDIS_INCLUDE})
target_link_libraries(gateway PRIVATE ${HIREDIS_LIB} pthread)

target_compile_options(gateway PRIVATE -Wall -Wextra)
