cmake_minimum_required(VERSION 3.22)
project(reanimated_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(reanimated_core STATIC
  src/UnifiedCore.cpp
  src/Runtime/HandleTable.cpp
  src/Runtime/ReleaseQueue.cpp
  src/Runtime/RunLoop.cpp
  src/Runtime/BundleModeLoader.cpp
  src/Frame/Frame.cpp
  src/Frame/FrameStore.cpp
  src/Frame/WorkletRegistry.cpp
  src/Frame/ShareableCell.cpp
  src/Reanimated/CssEngine.cpp
  src/Reanimated/LayoutAnimationManager.cpp
  src/Reanimated/MapperRegistry.cpp
  src/Reanimated/ReanimatedEngine.cpp
  src/Reanimated/ViewOverlayStore.cpp
)

target_include_directories(reanimated_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

# The core never includes <jsi/jsi.h>: GuardedRuntime lives in the header-only
# Runtime/JsiGuardedRuntime.h that only JSI-aware targets (host-jsi-gates,
# iOS/Android) include, so reanimated-dst builds without Hermes headers.
target_compile_options(reanimated_core PRIVATE
  -Wall -Wextra -Werror -Wswitch-enum -Wshadow -Wimplicit-fallthrough
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(reanimated_core PRIVATE -Wthread-safety)
endif()
