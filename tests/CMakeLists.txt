# Prefer a system Catch2 so an offline build works; fall back to fetching it.
find_package(Catch2 3 QUIET)

if(NOT Catch2_FOUND)
    message(STATUS "Catch2 not found locally — fetching v3.5.2")
    include(FetchContent)
    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG        v3.5.2
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(Catch2)
    # A fetched Catch2 does not put its CMake helpers on the module path the
    # way an installed one does.
    list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
endif()

include(Catch)

# One executable per test layer, so a failure names its layer and so the slow
# layers can be run on their own. See README.md, "Testing".
#
#   ob_test_basic        unit tests + component tests
#   ob_test_properties   randomised invariants, replay, zero-alloc check
#   ob_test_differential fast vs naive and fast vs map, identical event streams
#   ob_test_feed         ITCH reader, writer and replay (feed/)
#   ob_test_pipeline     the lock-free ring and the three-thread pipeline
#
# The std::map benchmark baseline (baseline/book_map.hpp) runs under all three
# layers alongside the two engines; the tests include it by relative path.
set(OB_TEST_TARGETS
    basic
    properties
    differential
    feed
    pipeline)

find_package(Threads REQUIRED)

foreach(layer IN LISTS OB_TEST_TARGETS)
    add_executable(ob_test_${layer} test_${layer}.cpp)
    target_link_libraries(ob_test_${layer}
        PRIVATE ob ob_flags Catch2::Catch2WithMain Threads::Threads)
    # --allow-running-no-tests: a Catch2 run that records no assertions exits
    # 4, and a test that SKIPs records none. The zero-allocation test skips
    # under sanitizers — ASan interposes the allocator, so the counter it
    # needs is compiled out — which made the whole sanitizer job fail on a
    # test that was correctly declining to run. The flag keeps SKIP reporting
    # as skipped rather than forcing it to fake an assertion.
    catch_discover_tests(ob_test_${layer} EXTRA_ARGS --allow-running-no-tests)
endforeach()

# The same harness and scenarios with no framework dependency at all — for
# environments without CMake or Catch2 (it builds with a bare compiler:
# g++ -std=c++23 -O2 -I include tests/standalone_runner.cpp). Registered in
# CTest so it cannot bitrot; arguments scale it up to the full definition-of-
# done run (see the file header).
add_executable(ob_test_standalone standalone_runner.cpp)
target_link_libraries(ob_test_standalone PRIVATE ob ob_flags Threads::Threads)
add_test(NAME standalone_runner COMMAND ob_test_standalone 200 200 60000)
