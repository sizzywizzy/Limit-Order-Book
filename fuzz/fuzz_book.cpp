// Fuzz target for the three books: the input is decoded into a sequence of
// operations, run through the fast engine, the oracle and the std::map
// baseline, and the three must emit identical events at every step and
// validate after each. At the end a fourth book is rebuilt from the fast
// engine's event log and must hold the same orders.
//
// This is the differential test of tests/harness.hpp driven by coverage
// instead of by a random generator: the geometry is tiny so that crossing,
// full books, self-trades and halts are a few bytes away.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "../baseline/book_map.hpp"
#include "ob/book_fast.hpp"
#include "ob/book_naive.hpp"
#include "ob/recovery.hpp"

namespace {

constexpr ob::Price kBase = 100;
constexpr std::size_t kTicks = 32;
constexpr std::size_t kCapacity = 12;

template <typename Book>
void apply(Book& book, const std::uint8_t* op) {
    const auto id = static_cast<ob::OrderId>(op[1] % 24);  // 0 is invalid: wanted
    const ob::Side side = (op[2] & 1) != 0 ? ob::Side::Sell : ob::Side::Buy;
    const auto type = static_cast<ob::OrderType>((op[2] >> 1) % 4);
    const auto owner = static_cast<ob::OwnerId>((op[2] >> 3) % 3);
    // Two ticks either side of the band, so out-of-band prices occur.
    const ob::Price price = kBase - 2 + static_cast<ob::Price>(op[3] % (kTicks + 4));
    const ob::Quantity qty = op[4] % 12;  // 0 is invalid: wanted
    switch (op[0] % 8) {
        case 0:
        case 1:
        case 2:
        case 3: book.submit(id, side, type, price, qty, owner); break;
        case 4: book.cancel(id); break;
        case 5: book.modify(id, price, qty); break;
        case 6:
            book.set_state((op[1] & 1) != 0 ? ob::TradingState::Halted
                                            : ob::TradingState::Open);
            break;
        default:
            book.set_stp_policy((op[1] & 1) != 0 ? ob::StpPolicy::CancelOldest
                                                 : ob::StpPolicy::CancelNewest);
            break;
    }
}

template <typename A, typename B>
bool same_state(const A& a, const B& b) {
    if (a.order_count() != b.order_count() || a.best_bid() != b.best_bid() ||
        a.best_ask() != b.best_ask() || a.state() != b.state()) {
        return false;
    }
    for (const ob::Side side : {ob::Side::Buy, ob::Side::Sell}) {
        if (a.front_order(side) != b.front_order(side)) {
            return false;
        }
        for (std::size_t t = 0; t < kTicks; ++t) {
            const ob::Price p = kBase + static_cast<ob::Price>(t);
            if (a.quantity_at(side, p) != b.quantity_at(side, p)) {
                return false;
            }
        }
    }
    for (ob::OrderId id = 0; id < 24; ++id) {
        if (a.open_quantity(id) != b.open_quantity(id)) {
            return false;
        }
    }
    return true;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    constexpr std::size_t kOpSize = 5;
    ob::FastBook<ob::VectorSink> fast(kBase, kTicks, kCapacity);
    ob::NaiveBook<ob::VectorSink> naive(kBase, kTicks, kCapacity);
    obbaseline::MapBook<ob::VectorSink> map(kBase, kTicks, kCapacity);
    std::vector<ob::Event> log;

    for (std::size_t at = 0; at + kOpSize <= size; at += kOpSize) {
        fast.sink().events.clear();
        naive.sink().events.clear();
        map.sink().events.clear();
        apply(fast, data + at);
        apply(naive, data + at);
        apply(map, data + at);
        if (fast.sink().events != naive.sink().events ||
            fast.sink().events != map.sink().events) {
            std::abort();  // the books disagree about what happened
        }
        if (fast.validate() != nullptr || naive.validate() != nullptr ||
            map.validate() != nullptr) {
            std::abort();  // a book broke one of its own invariants
        }
        log.insert(log.end(), fast.sink().events.begin(), fast.sink().events.end());
    }
    if (!same_state(fast, naive) || !same_state(fast, map)) {
        std::abort();
    }

    ob::FastBook<ob::NullSink> rebuilt(kBase, kTicks, kCapacity);
    if (ob::rebuild(rebuilt, log) != log.size() || rebuilt.validate() != nullptr ||
        !same_state(fast, rebuilt)) {
        std::abort();  // the event log did not reproduce the book
    }
    return 0;
}
