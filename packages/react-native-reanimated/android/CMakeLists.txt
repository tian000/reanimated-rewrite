cmake_minimum_required(VERSION 3.22)
project(rnreanimated LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# React Native 0.88 ships its JSI/fbjni and Hermes as prefab packages.
find_package(ReactAndroid REQUIRED CONFIG)
find_package(fbjni REQUIRED CONFIG)
find_package(hermes-engine CONFIG)

# The unified core (view overlay, mapper registry, layout animations, CSS engine).
get_filename_component(_REAL_ANDROID_DIR "${CMAKE_CURRENT_SOURCE_DIR}" REALPATH)
add_subdirectory("${_REAL_ANDROID_DIR}/../../core" reanimated_core_build)

add_library(rnreanimated SHARED
  src/main/cpp/ReanimatedPlatform.cpp
  src/main/cpp/ReanimatedProxy.cpp
  src/main/cpp/ReanimatedJni.cpp
)

# The Reanimated module itself does not create Hermes runtimes (worklets does), but
# it shares the JSI types, so link the Hermes target when the app has one; a build
# without Hermes (JSC) still links, because nothing here calls into the VM.
if(TARGET hermes-engine::libhermes)
  set(RNR_HERMES_TARGET hermes-engine::libhermes)
elseif(TARGET hermes-engine::hermesvm)
  set(RNR_HERMES_TARGET hermes-engine::hermesvm)
else()
  set(RNR_HERMES_TARGET "")
  message(STATUS
    "rnreanimated: no hermes-engine prefab target found; building against ReactAndroid::jsi only.")
endif()

target_link_libraries(rnreanimated PRIVATE
  reanimated_core
  ReactAndroid::jsi
  ReactAndroid::reactnative
  fbjni::fbjni
  android
  log
)

if(NOT RNR_HERMES_TARGET STREQUAL "")
  target_link_libraries(rnreanimated PRIVATE ${RNR_HERMES_TARGET})
endif()

target_include_directories(rnreanimated PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src/main/cpp"
)

# TigerStyle (P2): every target compiles clean under these, with -Werror.
target_compile_options(rnreanimated PRIVATE
  -Wall -Wextra -Werror -Wthread-safety -Wswitch-enum -Wshadow -Wimplicit-fallthrough
)
