cmake_minimum_required(VERSION 3.21)
project(lob_market_maker VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)  # for clang-tidy

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# -O3 comes from CMake's default Release flags for GCC/Clang; -march=native is
# added here (not in presets) so -DNDEBUG is kept and MSVC is unaffected.
option(LOB_NATIVE "Tune Release builds for the build machine (-march=native)" ON)
if(LOB_NATIVE AND NOT MSVC)
    add_compile_options($<$<CONFIG:Release,RelWithDebInfo>:-march=native>)
endif()

add_library(lob STATIC
    engine/src/order_book.cpp
    engine/src/matching_engine.cpp
    engine/src/lobster.cpp
)
target_include_directories(lob PUBLIC engine/include)
target_compile_features(lob PUBLIC cxx_std_20)
set_target_properties(lob PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(lob PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive->
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
)

option(BUILD_TESTING "Build test suite" OFF)
include(CTest)
if(BUILD_TESTING)
    include(FetchContent)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(googletest)
    add_subdirectory(engine/tests)
endif()

option(BUILD_BENCHMARKS "Build Google Benchmark targets" OFF)
if(BUILD_BENCHMARKS)
    include(FetchContent)
    FetchContent_Declare(
        googlebenchmark
        URL https://github.com/google/benchmark/archive/refs/tags/v1.9.1.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googlebenchmark)
    add_subdirectory(engine/bench)
endif()

# On by default only when scikit-build-core drives the build (uv sync /
# pip install), so plain C++ builds and CI don't need pybind11.
if(DEFINED SKBUILD)
    set(LOB_PYTHON_DEFAULT ON)
else()
    set(LOB_PYTHON_DEFAULT OFF)
endif()
option(BUILD_PYTHON "Build the pybind11 Python extension" ${LOB_PYTHON_DEFAULT})
if(BUILD_PYTHON)
    find_package(Python 3.12 REQUIRED COMPONENTS Interpreter Development.Module)
    find_package(pybind11 CONFIG REQUIRED)
    add_subdirectory(engine/bindings)
endif()
