cmake_minimum_required(VERSION 3.22)
project(reanimated_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(reanimated_core STATIC
  src/UnifiedCore.cpp
)

target_include_directories(reanimated_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_options(reanimated_core PRIVATE
  -Wall -Wextra -Werror -Wswitch-enum -Wshadow -Wimplicit-fallthrough
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(reanimated_core PRIVATE -Wthread-safety)
endif()
