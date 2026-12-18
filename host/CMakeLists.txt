cmake_minimum_required(VERSION 3.22)
project(reanimated_host LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(SANITIZER "" CACHE STRING "address | thread | empty")
set(HERMES_DESTROOT "${CMAKE_CURRENT_SOURCE_DIR}/../device/app/ios/Pods/hermes-engine/destroot"
    CACHE PATH "Optional Hermes macOS destroot for host-jsi-gates")

if(SANITIZER STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
elseif(SANITIZER STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../packages/core" reanimated_core_build)

# 1. Seeded Deterministic Simulation Testing (DST) runner — always built (no Hermes dependency).
add_executable(reanimated-dst src/dst_runner.cpp)
target_link_libraries(reanimated-dst PRIVATE reanimated_core)
target_compile_options(reanimated-dst PRIVATE
  -Wall -Wextra -Werror -Wswitch-enum -Wshadow -Wimplicit-fallthrough
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(reanimated-dst PRIVATE -Wthread-safety)
endif()

# 2. Real Hermes/JSI desktop gate runner — built whenever hermesvm.framework is available.
set(HERMES_FRAMEWORK_DIR "${HERMES_DESTROOT}/Library/Frameworks/macosx")
if(EXISTS "${HERMES_FRAMEWORK_DIR}/hermesvm.framework")
  add_library(hermesvm SHARED IMPORTED GLOBAL)
  set_target_properties(hermesvm PROPERTIES
    IMPORTED_LOCATION "${HERMES_FRAMEWORK_DIR}/hermesvm.framework/Versions/Current/hermesvm"
    INTERFACE_INCLUDE_DIRECTORIES "${HERMES_DESTROOT}/include"
  )
  add_executable(host-jsi-gates src/hermes_gates.cpp)
  target_link_libraries(host-jsi-gates PRIVATE reanimated_core hermesvm)
  target_compile_options(host-jsi-gates PRIVATE
    -Wall -Wextra -Werror -Wswitch-enum -Wshadow -Wimplicit-fallthrough
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(host-jsi-gates PRIVATE -Wthread-safety)
  endif()
  set_target_properties(host-jsi-gates PROPERTIES BUILD_RPATH "${HERMES_FRAMEWORK_DIR}")
else()
  message(STATUS "hermesvm.framework not found at ${HERMES_FRAMEWORK_DIR}; building reanimated-dst only. Pass -DHERMES_DESTROOT=... to enable host-jsi-gates.")
endif()
