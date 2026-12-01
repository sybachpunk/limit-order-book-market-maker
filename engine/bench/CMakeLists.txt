add_executable(lob_bench benchmarks.cpp)
target_link_libraries(lob_bench PRIVATE lob benchmark::benchmark)
target_compile_features(lob_bench PRIVATE cxx_std_20)

# Record the toolchain in the benchmark JSON context, so every published
# number carries the compiler and flags that produced it.
string(TOUPPER "${CMAKE_BUILD_TYPE}" lob_build_upper)
set(lob_flags "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${lob_build_upper}}")
if(LOB_NATIVE AND NOT MSVC)
    string(APPEND lob_flags " -march=native")
endif()
string(STRIP "${lob_flags}" lob_flags)
target_compile_definitions(lob_bench PRIVATE
    LOB_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
    LOB_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    LOB_CXX_FLAGS="${lob_flags}"
)
