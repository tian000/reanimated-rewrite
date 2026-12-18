cmake_minimum_required(VERSION 3.22)
project(rnreanimated LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(ReactAndroid REQUIRED CONFIG)
find_package(fbjni REQUIRED CONFIG)

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../core" reanimated_core_build)

add_library(rnreanimated SHARED
  src/main/cpp/ReanimatedJni.cpp
)

target_link_libraries(rnreanimated PRIVATE
  reanimated_core
  ReactAndroid::jsi
  ReactAndroid::reactnative
  fbjni::fbjni
  log
  android
)

target_compile_options(rnreanimated PRIVATE
  -Wall -Wextra -Werror -Wthread-safety -Wswitch-enum -Wshadow -Wimplicit-fallthrough
)
