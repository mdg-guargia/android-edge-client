cmake_minimum_required(VERSION 3.16)
project(worker CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_path(HIREDIS_INCLUDE hiredis/hiredis.h REQUIRED)
find_library(HIREDIS_LIB hiredis REQUIRED)

find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)

add_executable(worker src/main.cpp)
target_include_directories(worker PRIVATE ${HIREDIS_INCLUDE})
target_link_libraries(worker PRIVATE ${HIREDIS_LIB} ${OpenCV_LIBS} pthread)

target_compile_options(worker PRIVATE -Wall -Wextra)
