cmake_minimum_required(VERSION 3.22)
project(reanimated_host LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(SANITIZER "" CACHE STRING "address | thread | empty")

if(SANITIZER STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
elseif(SANITIZER STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../packages/core" reanimated_core_build)

add_executable(reanimated-dst src/dst_runner.cpp)
target_link_libraries(reanimated-dst PRIVATE reanimated_core)
target_compile_options(reanimated-dst PRIVATE
  -Wall -Wextra -Werror -Wswitch-enum -Wshadow -Wimplicit-fallthrough
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(reanimated-dst PRIVATE -Wthread-safety)
endif()
