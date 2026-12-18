cmake_minimum_required(VERSION 3.22)
project(rnworklets LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# React Native 0.88 ships its JSI/fbjni and Hermes as prefab packages.
find_package(ReactAndroid REQUIRED CONFIG)
find_package(fbjni REQUIRED CONFIG)
find_package(hermes-engine CONFIG)

# The unified core (state machines, frame codec, worklet registry, shareables).
get_filename_component(_REAL_ANDROID_DIR "${CMAKE_CURRENT_SOURCE_DIR}" REALPATH)
add_subdirectory("${_REAL_ANDROID_DIR}/../../core" reanimated_core_build)

add_library(rnworklets SHARED
  src/main/cpp/WorkletsCommon.cpp
  src/main/cpp/WorkletsSerializable.cpp
  src/main/cpp/WorkletsCodec.cpp
  src/main/cpp/WorkletsRuntime.cpp
  src/main/cpp/WorkletsEngine.cpp
  src/main/cpp/WorkletsProxy.cpp
  src/main/cpp/WorkletsJni.cpp
)

# Hermes: RN 0.88 exposes the Hermes VM under two prefab target names depending on
# how the app was linked (libhermes for the JSI build, hermesvm for the full VM).
# Pick whichever exists so this file works with both, and fail loudly when neither
# does, because the UI/Worker runtimes are real Hermes runtimes.
if(TARGET hermes-engine::libhermes)
  set(RNW_HERMES_TARGET hermes-engine::libhermes)
elseif(TARGET hermes-engine::hermesvm)
  set(RNW_HERMES_TARGET hermes-engine::hermesvm)
else()
  message(FATAL_ERROR
    "rnworklets: no hermes-engine prefab target found (looked for "
    "hermes-engine::libhermes and hermes-engine::hermesvm). Build the app with Hermes "
    "enabled; the Worklet Runtimes are real Hermes runtimes.")
endif()

target_link_libraries(rnworklets PRIVATE
  reanimated_core
  ${RNW_HERMES_TARGET}
  ReactAndroid::jsi
  ReactAndroid::reactnative
  fbjni::fbjni
  android
  log
)

target_include_directories(rnworklets PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src/main/cpp"
)

# TigerStyle (P2): every target compiles clean under these, with -Werror.
target_compile_options(rnworklets PRIVATE
  -Wall -Wextra -Werror -Wthread-safety -Wswitch-enum -Wshadow -Wimplicit-fallthrough
)
