// Layer 3 — differential tests.
//
// NaiveBook and FastBook consume identical random sequences and their entire
// output event streams must compare equal after every operation — not just
// the final book state, because two engines can agree on where they end up
// and disagree about how they got there. Observable state (best prices,
// depth snapshots, order counts) and both engines' structural invariants are
// cross-checked at regular checkpoints as well.
//
// This is the layer that licenses every claim the README makes about the
// optimised engine. The phase 2 definition of done — 1,000,000+ operations —
// lives behind the [.slow] tag for deliberate runs:
//
//     ./ob_test_differential "[slow]"
//
// Run this layer under the sanitised build too (cmake -DOB_SANITIZE=ON): the
// pool's use-after-free hazard (ARCHITECTURE.md 3.5) is exactly the kind of
// bug that produces identical output right up until it does not.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>

#include "../baseline/book_map.hpp"
#include "harness.hpp"

namespace {
using MapBook = obbaseline::MapBook<ob::VectorSink>;
}  // namespace

// Even and odd seeds run under the two self-trade policies (harness.hpp,
// policy_for), so every seed list here has both.
TEST_CASE("naive and fast engines emit identical event streams", "[differential]") {
    for (const std::uint64_t seed : {1ull, 2ull, 31337ull, 987654322ull}) {
        const std::string err =
            obtest::run_differential(seed, obtest::BookParams{}, 40000);
        INFO(err);
        REQUIRE(err.empty());
    }
}

TEST_CASE("differential across book geometries", "[differential]") {
    // Narrow band and tiny capacity force constant crossing, level churn and
    // capacity rejections; a wide band exercises the bitmap's upper tiers.
    struct Geometry {
        obtest::BookParams params;
        std::size_t ops;
    };
    const Geometry geometries[] = {
        {{1000, 64, 128}, 30000},    // cramped: heavy crossing and rejects
        {{500, 8192, 2048}, 30000},  // wide: sparse levels, deep bitmap
    };
    for (const auto& g : geometries) {
        for (const std::uint64_t seed : {7ull, 8ull}) {
            const std::string err = obtest::run_differential(seed, g.params, g.ops);
            INFO(err);
            REQUIRE(err.empty());
        }
    }
}

// The benchmark baseline is held to the same standard as the oracle: a
// baseline that diverged from the engine would make every speedup figure a
// comparison between two different programs.
TEST_CASE("map baseline and fast engine emit identical event streams",
          "[differential][map]") {
    for (const std::uint64_t seed : {1ull, 2ull, 31337ull, 987654322ull}) {
        const std::string err = obtest::run_differential_against<MapBook>(
            "map", seed, obtest::BookParams{}, 40000);
        INFO(err);
        REQUIRE(err.empty());
    }
    for (const obtest::BookParams& params :
         {obtest::BookParams{1000, 64, 128}, obtest::BookParams{500, 8192, 2048}}) {
        for (const std::uint64_t seed : {7ull, 8ull}) {
            const std::string err =
                obtest::run_differential_against<MapBook>("map", seed, params, 30000);
            INFO(err);
            REQUIRE(err.empty());
        }
    }
}

// 500,000 operations under each self-trade policy, against each other book.
TEST_CASE("1,000,000-operation differential", "[.slow][differential]") {
    for (const std::uint64_t seed : {31337ull, 31338ull}) {
        std::string err = obtest::run_differential(seed, obtest::BookParams{}, 500000);
        if (err.empty()) {
            err = obtest::run_differential_against<MapBook>("map", seed,
                                                            obtest::BookParams{}, 500000);
        }
        INFO(err);
        REQUIRE(err.empty());
    }
}
