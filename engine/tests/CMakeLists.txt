add_executable(lob_tests
    order_book_test.cpp
    matching_engine_test.cpp
)

target_link_libraries(lob_tests PRIVATE lob GTest::gtest_main)
target_compile_features(lob_tests PRIVATE cxx_std_20)

include(GoogleTest)
# PRE_TEST: list tests when ctest runs, not at build time, so a build never
# fails just because the fresh binary can't be executed yet (cross builds,
# sanitizer runtimes not on PATH, application-control policies).
gtest_discover_tests(lob_tests DISCOVERY_MODE PRE_TEST)

# Separate binary: it replaces the global operator new to count allocations.
add_executable(lob_alloc_tests allocation_test.cpp)
target_link_libraries(lob_alloc_tests PRIVATE lob GTest::gtest_main)
target_compile_features(lob_alloc_tests PRIVATE cxx_std_20)
gtest_discover_tests(lob_alloc_tests DISCOVERY_MODE PRE_TEST)
