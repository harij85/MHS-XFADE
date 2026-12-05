cmake_minimum_required(VERSION 3.24)
project(xfade VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

option(XFADE_BUILD_TESTS "Build unit and realtime tests" ON)
option(XFADE_BUILD_TOOLS "Build xfade_render and xfade_live" ON)

# Core library: no host dependencies (Accelerate is a system framework).
add_library(xfade_core STATIC
  src/core_version.cpp
  src/dsp/true_peak.cpp
  src/dsp/true_peak_limiter.cpp
  src/mixer/mixer_core.cpp)
target_include_directories(xfade_core PUBLIC include PRIVATE src)
target_link_libraries(xfade_core PUBLIC "-framework Accelerate")

if(XFADE_BUILD_TOOLS)
  find_package(SndFile CONFIG REQUIRED)

  # Shared by the offline tools: benchmark spec parsing and audio file I/O.
  add_library(xfade_tools_common STATIC
    tools/common/benchmark_spec.cpp
    tools/common/audio_file.cpp)
  target_include_directories(xfade_tools_common PUBLIC tools/common)
  target_link_libraries(xfade_tools_common PUBLIC SndFile::sndfile)

  add_executable(xfade_render
    tools/xfade_render/main.cpp
    tools/xfade_render/renders.cpp
    tools/xfade_render/render_report.cpp)
  target_link_libraries(xfade_render PRIVATE xfade_core xfade_tools_common)
endif()

if(XFADE_BUILD_TESTS)
  enable_testing()
  find_package(GTest CONFIG REQUIRED)
  include(GoogleTest)
  add_subdirectory(tests)
endif()
