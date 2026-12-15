#pragma once

#include <array>
#include <cstddef>
#include <iterator>
#include <list>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>

#include "ob/events.hpp"
#include "ob/instrument.hpp"
#include "ob/order.hpp"
#include "ob/types.hpp"

// The performance baseline: a conventional std::map order book.
//
//   Price levels    std::map<Price, Level> per side — O(log P), a node per level
//   Best bid/ask    map end / begin — O(1)
//   FIFO per level  std::list<Order> — a node per order
//   Id lookup       std::unordered_map<OrderId, Locator> — O(1) expected
//   Order storage   the default allocator
//
// This is what FastBook is measured against (DECISIONS.md 011). It is written
// the way a competent first version is: the id map is reserved to capacity at
// construction so it never rehashes, and the locator keeps both iterators so
// cancel does not walk the tree. Nothing here is slowed down on purpose.
//
// It is not part of the engine, which is why it lives outside include/ob/ and
// in its own namespace: the engine contains no map (DECISIONS.md 010), and the
// baseline exists to be the thing the engine avoids.
//
// Semantics are those of ARCHITECTURE.md 4 and are identical, event for
// event, to FastBook and NaiveBook — the same unit scenarios, property
// sequences and differential runs hold it to that.

namespace obbaseline {

template <ob::EventSink Sink = ob::NullSink>
class MapBook {
public:
    MapBook(ob::Price base_price, std::size_t num_ticks, std::size_t capacity)
        : MapBook(ob::OptionSeries{}, base_price, num_ticks, capacity) {}

    MapBook(const ob::OptionSeries& series, ob::Price base_price, std::size_t num_ticks,
            std::size_t capacity)
        : base_(base_price), num_ticks_(num_ticks), capacity_(capacity), series_(series) {
        index_.reserve(capacity);
    }

    MapBook(const MapBook&) = delete;
    MapBook& operator=(const MapBook&) = delete;

    // ---- commands ---------------------------------------------------------

    void submit(ob::OrderId id, ob::Side side, ob::OrderType type, ob::Price price,
                ob::Quantity qty, ob::OwnerId owner = 0) {
        using ob::Event;
        using ob::RejectReason;
        if (state_ == ob::TradingState::Halted) {
            sink_(Event::rejected(id, side, RejectReason::Halted, price, qty));
            return;
        }
        if (id == 0) {
            sink_(Event::rejected(id, side, RejectReason::InvalidId, price, qty));
            return;
        }
        if (index_.contains(id)) {
            sink_(Event::rejected(id, side, RejectReason::DuplicateId, price, qty));
            return;
        }
        if (qty == 0) {
            sink_(Event::rejected(id, side, RejectReason::ZeroQuantity, price, qty));
            return;
        }
        if (type != ob::OrderType::Market && !in_band(price)) {
            sink_(Event::rejected(id, side, RejectReason::PriceOutOfRange, price, qty));
            return;
        }
        if (type == ob::OrderType::Limit && index_.size() == capacity_) {
            sink_(Event::rejected(id, side, RejectReason::CapacityExhausted, price, qty));
            return;
        }

        const ob::Price limit =
            type == ob::OrderType::Market
                ? (side == ob::Side::Buy ? base_ + static_cast<ob::Price>(num_ticks_) - 1
                                         : base_)
                : price;

        if (type == ob::OrderType::FOK &&
            fillable_quantity(side, limit, qty, owner) < qty) {
            sink_(Event::rejected(id, side, RejectReason::FokUnfillable, price, qty));
            return;
        }

        const Matched m = match(id, side, limit, qty, owner);
        if (m.remaining > 0 && type == ob::OrderType::Limit && !m.self_trade) {
            rest(id, side, price, m.remaining, owner);
            return;
        }
        sink_(Event::done(id, side, price, m.remaining,
                          m.remaining == 0 ? ob::EndReason::Filled
                          : m.self_trade   ? ob::EndReason::SelfTrade
                                           : ob::EndReason::Expired));
    }

    void cancel(ob::OrderId id) {
        const auto found = index_.find(id);
        if (found == index_.end()) {
            sink_(ob::Event::rejected(id, ob::Side::Buy, ob::RejectReason::UnknownOrder,
                                      0, 0));
            return;
        }
        const ob::Order& o = *found->second.order;
        sink_(ob::Event::cancelled(id, o.side, o.price, o.qty));
        remove(found);
    }

    void modify(ob::OrderId id, ob::Price new_price, ob::Quantity new_qty) {
        const auto found = index_.find(id);
        if (found == index_.end()) {
            sink_(ob::Event::rejected(id, ob::Side::Buy, ob::RejectReason::UnknownOrder,
                                      new_price, new_qty));
            return;
        }
        ob::Order& o = *found->second.order;
        if (new_qty == 0) {
            sink_(ob::Event::cancelled(id, o.side, o.price, o.qty));
            remove(found);
            return;
        }
        if (new_price == o.price && new_qty <= o.qty) {
            found->second.level->second.agg -= o.qty - new_qty;
            o.qty = new_qty;
            sink_(ob::Event::reduced(id, o.side, o.price, new_qty));
            return;
        }
        if (state_ == ob::TradingState::Halted) {
            sink_(ob::Event::rejected(id, o.side, ob::RejectReason::Halted, new_price,
                                      new_qty));
            return;
        }
        const ob::Side side = o.side;
        const ob::OwnerId owner = o.owner;
        sink_(ob::Event::cancelled(id, side, o.price, o.qty));
        remove(found);
        submit(id, side, ob::OrderType::Limit, new_price, new_qty, owner);
    }

    // ---- state and policy -------------------------------------------------

    void set_state(ob::TradingState s) {
        if (s == state_) {
            return;
        }
        state_ = s;
        sink_(ob::Event::state_changed(s));
    }
    [[nodiscard]] ob::TradingState state() const noexcept { return state_; }

    void set_stp_policy(ob::StpPolicy p) noexcept { stp_ = p; }
    [[nodiscard]] ob::StpPolicy stp_policy() const noexcept { return stp_; }

    // ---- queries ----------------------------------------------------------

    [[nodiscard]] std::optional<ob::Price> best_bid() const noexcept {
        const Levels& bids = side_of(ob::Side::Buy);
        if (bids.empty()) {
            return std::nullopt;
        }
        return std::prev(bids.end())->first;
    }

    [[nodiscard]] std::optional<ob::Price> best_ask() const noexcept {
        const Levels& asks = side_of(ob::Side::Sell);
        if (asks.empty()) {
            return std::nullopt;
        }
        return asks.begin()->first;
    }

    [[nodiscard]] ob::Quantity quantity_at(ob::Side side, ob::Price price) const {
        const Levels& levels = side_of(side);
        const auto it = levels.find(price);
        return it == levels.end() ? 0 : it->second.agg;
    }

    [[nodiscard]] std::optional<ob::Quantity> open_quantity(ob::OrderId id) const {
        const auto found = index_.find(id);
        if (found == index_.end()) {
            return std::nullopt;
        }
        return found->second.order->qty;
    }

    [[nodiscard]] std::size_t order_count() const noexcept { return index_.size(); }

    // The order the next opposite taker would trade with first.
    [[nodiscard]] std::optional<ob::OrderId> front_order(ob::Side side) const {
        const Levels& levels = side_of(side);
        if (levels.empty()) {
            return std::nullopt;
        }
        const Level& best = side == ob::Side::Buy ? std::prev(levels.end())->second
                                                  : levels.begin()->second;
        return best.fifo.front().id;
    }

    // Level-2 depth, best price first.
    std::size_t snapshot(ob::Side side, std::span<ob::LevelView> out) const {
        const Levels& levels = side_of(side);
        std::size_t n = 0;
        const auto row = [](const auto& kv) {
            return ob::LevelView{kv.first, kv.second.agg,
                                 static_cast<std::uint32_t>(kv.second.fifo.size())};
        };
        if (side == ob::Side::Buy) {
            for (auto it = levels.rbegin(); it != levels.rend() && n < out.size(); ++it) {
                out[n++] = row(*it);
            }
        } else {
            for (auto it = levels.begin(); it != levels.end() && n < out.size(); ++it) {
                out[n++] = row(*it);
            }
        }
        return n;
    }

    [[nodiscard]] const ob::OptionSeries& instrument() const noexcept { return series_; }
    [[nodiscard]] ob::Price base_price() const noexcept { return base_; }
    [[nodiscard]] std::size_t num_ticks() const noexcept { return num_ticks_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    [[nodiscard]] Sink& sink() noexcept { return sink_; }
    [[nodiscard]] const Sink& sink() const noexcept { return sink_; }

    // Structural invariants for the property layer. Returns nullptr when all
    // hold, else a description.
    [[nodiscard]] const char* validate() const {
        const auto bb = best_bid();
        const auto ba = best_ask();
        if (bb && ba && *bb >= *ba) {
            return "book is crossed";
        }
        std::size_t seen = 0;
        for (const ob::Side side : {ob::Side::Buy, ob::Side::Sell}) {
            for (auto lit = side_of(side).begin(); lit != side_of(side).end(); ++lit) {
                const Level& level = lit->second;
                if (level.fifo.empty()) {
                    return "active level is empty";
                }
                ob::Quantity sum = 0;
                for (auto oit = level.fifo.begin(); oit != level.fifo.end(); ++oit) {
                    if (oit->side != side || oit->price != lit->first) {
                        return "order filed under the wrong level";
                    }
                    if (oit->qty == 0) {
                        return "resting order has zero quantity";
                    }
                    const auto found = index_.find(oit->id);
                    if (found == index_.end() || found->second.level != lit ||
                        found->second.order != oit) {
                        return "id index does not resolve to the resting order";
                    }
                    sum += oit->qty;
                }
                if (sum != level.agg) {
                    return "cached level aggregate has drifted";
                }
                seen += level.fifo.size();
            }
        }
        if (seen != index_.size()) {
            return "id index size does not match resting orders";
        }
        return nullptr;
    }

private:
    struct Level {
        ob::Quantity agg{0};
        std::list<ob::Order> fifo;
    };
    // Both sides ascending by price: the best bid is the last element, the
    // best ask the first. One map type keeps one iterator type in Locator.
    using Levels = std::map<ob::Price, Level>;

    // Where a resting order lives. Both iterators stay valid until their own
    // element is erased, which is what makes cancel O(1) without a tree walk.
    struct Locator {
        typename Levels::iterator level;
        typename std::list<ob::Order>::iterator order;
    };
    using Index = std::unordered_map<ob::OrderId, Locator>;

    [[nodiscard]] bool in_band(ob::Price p) const noexcept {
        return p >= base_ && p < base_ + static_cast<ob::Price>(num_ticks_);
    }
    [[nodiscard]] Levels& side_of(ob::Side s) noexcept {
        return sides_[static_cast<std::size_t>(s)];
    }
    [[nodiscard]] const Levels& side_of(ob::Side s) const noexcept {
        return sides_[static_cast<std::size_t>(s)];
    }

    // Total opposite-side quantity at prices crossing `limit`, stopping once
    // `need` is covered. FOK pre-pass only.
    [[nodiscard]] ob::Quantity crossable_quantity(ob::Side side, ob::Price limit,
                                                  ob::Quantity need) const {
        const Levels& levels = side_of(ob::opposite(side));
        ob::Quantity avail = 0;
        const auto take = [&](const auto& kv) {
            if (!ob::is_better_or_equal(side, limit, kv.first)) {
                return false;
            }
            avail += kv.second.agg;
            return avail < need;
        };
        if (side == ob::Side::Buy) {
            for (auto it = levels.begin(); it != levels.end() && take(*it); ++it) {
            }
        } else {
            for (auto it = levels.rbegin(); it != levels.rend() && take(*it); ++it) {
            }
        }
        return avail;
    }

    // What a fill-or-kill order of `owner` could actually fill: every order
    // in priority order, minus what self-trade prevention would keep from it.
    [[nodiscard]] ob::Quantity fillable_quantity(ob::Side side, ob::Price limit,
                                                 ob::Quantity need,
                                                 ob::OwnerId owner) const {
        if (owner == 0) {
            return crossable_quantity(side, limit, need);
        }
        const Levels& levels = side_of(ob::opposite(side));
        ob::Quantity avail = 0;
        // Returns false when the walk is over: past the limit, enough found,
        // or blocked by the taker's own order.
        const auto take = [&](const auto& kv) {
            if (!ob::is_better_or_equal(side, limit, kv.first)) {
                return false;
            }
            for (const ob::Order& o : kv.second.fifo) {
                if (o.owner == owner) {
                    if (stp_ == ob::StpPolicy::CancelNewest) {
                        return false;
                    }
                    continue;
                }
                avail += o.qty;
                if (avail >= need) {
                    return false;
                }
            }
            return true;
        };
        if (side == ob::Side::Buy) {
            for (auto it = levels.begin(); it != levels.end() && take(*it); ++it) {
            }
        } else {
            for (auto it = levels.rbegin(); it != levels.rend() && take(*it); ++it) {
            }
        }
        return avail;
    }

    struct Matched {
        ob::Quantity remaining;
        bool self_trade;
    };

    // Price-time priority sweep.
    Matched match(ob::OrderId taker, ob::Side side, ob::Price limit, ob::Quantity qty,
                  ob::OwnerId owner) {
        Levels& levels = side_of(ob::opposite(side));
        ob::Quantity remaining = qty;
        bool self_trade = false;
        while (remaining > 0 && !levels.empty()) {
            const auto lit =
                side == ob::Side::Buy ? levels.begin() : std::prev(levels.end());
            if (!ob::is_better_or_equal(side, limit, lit->first)) {
                break;
            }
            Level& level = lit->second;
            while (remaining > 0 && !level.fifo.empty()) {
                ob::Order& maker = level.fifo.front();
                if (owner != 0 && maker.owner == owner) {
                    if (stp_ == ob::StpPolicy::CancelNewest) {
                        self_trade = true;
                        break;
                    }
                    sink_(ob::Event::cancelled(maker.id, maker.side, lit->first,
                                               maker.qty, ob::EndReason::SelfTrade));
                    level.agg -= maker.qty;
                    index_.erase(maker.id);
                    level.fifo.pop_front();
                    continue;
                }
                const ob::Quantity fill = remaining < maker.qty ? remaining : maker.qty;
                maker.qty -= fill;
                level.agg -= fill;
                remaining -= fill;
                sink_(ob::Event::trade(taker, maker.id, side, lit->first, fill));
                if (maker.qty == 0) {
                    index_.erase(maker.id);
                    level.fifo.pop_front();
                }
            }
            if (level.fifo.empty()) {
                levels.erase(lit);
            }
            if (self_trade) {
                break;
            }
        }
        return Matched{remaining, self_trade};
    }

    void rest(ob::OrderId id, ob::Side side, ob::Price price, ob::Quantity qty,
              ob::OwnerId owner) {
        const auto lit = side_of(side).try_emplace(price).first;
        Level& level = lit->second;
        level.fifo.push_back(
            ob::Order{id, side, ob::OrderType::Limit, price, qty, owner});
        level.agg += qty;
        index_.emplace(id, Locator{lit, std::prev(level.fifo.end())});
        sink_(ob::Event::accepted(id, side, price, qty, owner));
    }

    void remove(typename Index::iterator found) {
        const Locator loc = found->second;
        Level& level = loc.level->second;
        level.agg -= loc.order->qty;
        const ob::Side side = loc.order->side;
        level.fifo.erase(loc.order);
        if (level.fifo.empty()) {
            side_of(side).erase(loc.level);
        }
        index_.erase(found);
    }

    ob::Price base_;
    std::size_t num_ticks_;
    std::size_t capacity_;
    ob::OptionSeries series_;
    std::array<Levels, 2> sides_;  // [Buy, Sell]
    Index index_;
    ob::TradingState state_{ob::TradingState::Open};
    ob::StpPolicy stp_{ob::StpPolicy::CancelNewest};
    [[no_unique_address]] Sink sink_{};
};

}  // namespace obbaseline
