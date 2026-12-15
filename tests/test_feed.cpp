// Test layer for the market-data side: the ITCH 5.0 reader and writer, and
// the replay that checks a feed's executions against the book
// (feed/, DECISIONS.md 016).
//
// The scenarios are in feed_scenarios.hpp so the framework-free standalone
// runner executes the same ones.

#include <catch2/catch_test_macros.hpp>

#include <string>

#include "feed_scenarios.hpp"

TEST_CASE("ITCH reader, writer and replay", "[feed]") {
    obtest::feed_scenarios([](bool ok, const std::string& what) {
        INFO(what);
        REQUIRE(ok);
    });
}
