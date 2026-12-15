#pragma once

#include <cstdint>

// Core value types shared by every engine implementation.
//
// See DECISIONS.md 001 for why prices are integers rather than floating point.

namespace ob {

// Price in ticks, counted from a base price that each book documents at
// construction. A tick is the instrument's minimum price increment; the
// conversion between ticks and a display price happens at the API boundary and
// in exactly one place.
//
// Signed, because the difference of two prices is a meaningful quantity and
// unsigned subtraction wraps.
using Price = std::int64_t;

// Quantity in lots, where one lot is the instrument's minimum tradeable unit.
// Never fractional: an order for half a lot is not representable and is
// rejected at the boundary.
using Quantity = std::uint64_t;

// Client-assigned order identifier. Uniqueness among live orders is the
// caller's responsibility; the engine rejects a duplicate against a live order
// rather than silently overwriting it.
using OrderId = std::uint64_t;

// Who an order belongs to, for self-trade prevention (DECISIONS.md 013).
// 0 means "no owner": such an order is never prevented from trading.
using OwnerId = std::uint16_t;

enum class Side : std::uint8_t {
    Buy,
    Sell,
};

// What the book does when an incoming order would trade with a resting order
// of the same non-zero owner (DECISIONS.md 013).
enum class StpPolicy : std::uint8_t {
    CancelNewest,  // stop the incoming order and discard its remainder
    CancelOldest,  // remove the resting order and keep matching
};

// DECISIONS.md 014.
enum class TradingState : std::uint8_t {
    Open,    // orders are accepted and matched
    Halted,  // new orders are rejected; cancels and reductions still work
};

enum class OrderType : std::uint8_t {
    Limit,   // rests any residual quantity at its limit price
    Market,  // no limit price; residual is discarded
    IOC,     // immediate-or-cancel: fill what is available, discard the rest
    FOK,     // fill-or-kill: fill entirely or reject entirely
};

// Bids and asks are mirrored rather than duplicated: the matching logic is
// written once and parameterised on side. See DECISIONS.md 002.
constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

// Sentinel for "no slot" in the index-linked structures of the optimised
// engine (order pool, intrusive FIFOs, tiered bitmap, id index). Slots are
// 32-bit indices rather than pointers: half the size, so twice the link
// density per cache line. See DECISIONS.md 004.
inline constexpr std::uint32_t npos32 = 0xFFFFFFFFu;

// One row of a level-2 depth snapshot, best price first.
struct LevelView {
    Price price{0};
    Quantity qty{0};     // cached aggregate resting quantity
    std::uint32_t orders{0};  // number of resting orders at this price

    friend bool operator==(const LevelView&, const LevelView&) = default;
};

// True if `price` is at least as good as `reference` for a participant on
// `side` — higher is better for a buyer, lower for a seller. This is the single
// definition of "better price" used by every price comparison in the engine.
constexpr bool is_better_or_equal(Side side, Price price, Price reference) noexcept {
    return side == Side::Buy ? price >= reference : price <= reference;
}

}  // namespace ob
