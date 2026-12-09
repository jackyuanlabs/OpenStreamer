cmake_minimum_required(VERSION 3.25)

project(OpenStreamer VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(OPENSTREAMER_BUILD_TESTS "Build unit tests" ON)

set(OPENSTREAMER_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(OPENSTREAMER_PROTO_DIR "${OPENSTREAMER_ROOT}/proto")

if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus)
  add_compile_definitions(_WIN32_WINNT=0x0A00 NOMINMAX WIN32_LEAN_AND_MEAN)
else()
  add_compile_options(-Wall -Wextra)
endif()

# Put every executable (and the copied ffmpeg DLLs) in one folder per configuration.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

find_package(Protobuf CONFIG REQUIRED)
find_package(gRPC CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)

include(cmake/FFmpeg.cmake)

add_subdirectory(common)
add_subdirectory(worker)
add_subdirectory(manager)

if(OPENSTREAMER_BUILD_TESTS)
  enable_testing()
  find_package(GTest CONFIG REQUIRED)
  add_subdirectory(tests)
endif()
