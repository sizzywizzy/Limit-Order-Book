// Test layer for the concurrent side: the single-producer single-consumer
// ring and the read/match/publish pipeline built on it (DECISIONS.md 017).
//
// Build this layer with -DOB_TSAN=ON as well: on x86 a wrong memory ordering
// in the ring rarely gives a wrong answer, but ThreadSanitizer reports it as
// the data race it is.

#include <catch2/catch_test_macros.hpp>

#include <string>

#include "pipeline_scenarios.hpp"

TEST_CASE("lock-free ring and three-thread pipeline", "[pipeline]") {
    obtest::pipeline_scenarios([](bool ok, const std::string& what) {
        INFO(what);
        REQUIRE(ok);
    });
}
