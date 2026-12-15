#pragma once

// A synthetic ITCH day: random order flow run through this repository's own
// engine, published as the ITCH messages an exchange running that engine
// would send.
//
// What it is for: exercising the reader, the writer and the replay end to
// end without the multi-gigabyte NASDAQ file, in tests, in CI and in the
// fuzzer's seed inputs. What it is not: evidence about real markets. The
// executions in it come from this engine, so replaying it through this
// engine agrees by construction. Only a real file tests the engine's
// priority rules against an exchange's.

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "itch.hpp"
#include "itch_writer.hpp"
#include "ob/book_fast.hpp"

namespace obfeed {

struct SynthConfig {
    std::uint64_t seed{1};
    std::size_t operations{100000};  // order-entry actions, not messages
    std::string symbol{"OBSYN"};
    std::uint16_t locate{7};
    std::uint32_t units_per_tick{100};
    ob::Price open_ticks{15000};  // 150.00 at one cent a tick
    std::size_t num_ticks{std::size_t{1} << 16};
    std::size_t capacity{std::size_t{1} << 16};
};

struct SynthSummary {
    std::uint64_t messages{0};
    std::uint64_t adds{0};
    std::uint64_t executions{0};
    std::uint64_t cancels{0};
    std::uint64_t deletes{0};
    std::uint64_t replaces{0};
    std::size_t resting_at_end{0};
};

// Appends the day to `out` and returns what was written.
inline SynthSummary synthesize(const SynthConfig& cfg, std::vector<itch::Byte>& out) {
    using ob::OrderType;
    using ob::Side;

    itch::Writer w(out);
    SynthSummary sum;
    std::mt19937_64 rng(cfg.seed);
    const auto rnd = [&rng](std::uint64_t n) { return rng() % n; };

    ob::FastBook<ob::VectorSink> exchange(0, cfg.num_ticks, cfg.capacity);
    const ob::Price hi = static_cast<ob::Price>(cfg.num_ticks) - 1;

    // Resting orders, kept from the exchange's own events.
    struct Rest {
        ob::Quantity qty;
        ob::Price price;
        Side side;
        std::size_t pos;
    };
    std::unordered_map<ob::OrderId, Rest> rest;
    std::vector<ob::OrderId> ids;
    const auto drop = [&](ob::OrderId id) {
        const auto it = rest.find(id);
        const std::size_t pos = it->second.pos;
        ids[pos] = ids.back();
        rest[ids[pos]].pos = pos;
        ids.pop_back();
        rest.erase(id);
    };

    std::uint64_t ts = 14'400'000'000'000ull;  // 04:00:00
    std::uint64_t next_ref = 1000;
    std::uint64_t next_match = 1;
    const std::uint16_t other = static_cast<std::uint16_t>(cfg.locate + 1);
    const auto price_units = [&cfg](ob::Price ticks) {
        return static_cast<std::uint32_t>(ticks) * cfg.units_per_tick;
    };
    const auto tick = [&] {
        ts += 1 + rnd(40'000);
        ++sum.messages;
        return ts;
    };

    // Publishes what the exchange just did. `replaced` is the reference a
    // cancel-replace retired, so the pair goes out as one U message.
    const auto publish = [&](ob::OrderId replaced) {
        bool replacement_rested = false;
        for (const ob::Event& e : exchange.sink().events) {
            const auto shares = static_cast<std::uint32_t>(e.qty);
            switch (e.type) {
                case ob::EventType::Accepted: {
                    ids.push_back(e.id);
                    rest[e.id] = {e.qty, e.price, e.side, ids.size() - 1};
                    if (replaced != 0) {
                        w.replace(cfg.locate, tick(), replaced, e.id, shares,
                                  price_units(e.price));
                        ++sum.replaces;
                        replacement_rested = true;
                    } else if (rnd(4) == 0) {
                        w.add_attributed(cfg.locate, tick(), e.id, e.side == Side::Buy,
                                         shares, cfg.symbol, price_units(e.price),
                                         "OBMM");
                        ++sum.adds;
                    } else {
                        w.add(cfg.locate, tick(), e.id, e.side == Side::Buy, shares,
                              cfg.symbol, price_units(e.price));
                        ++sum.adds;
                    }
                    break;
                }
                case ob::EventType::Trade: {
                    w.executed(cfg.locate, tick(), e.maker_id, shares, next_match++);
                    ++sum.executions;
                    Rest& r = rest[e.maker_id];
                    r.qty -= e.qty;
                    if (r.qty == 0) {
                        drop(e.maker_id);
                    }
                    break;
                }
                case ob::EventType::Reduced: {
                    Rest& r = rest[e.id];
                    w.cancel(cfg.locate, tick(), e.id,
                             static_cast<std::uint32_t>(r.qty - e.qty));
                    ++sum.cancels;
                    r.qty = e.qty;
                    break;
                }
                case ob::EventType::Cancelled:
                    if (e.id != replaced) {
                        w.del(cfg.locate, tick(), e.id);
                        ++sum.deletes;
                    }
                    drop(e.id);
                    break;
                case ob::EventType::Rejected:
                case ob::EventType::Done:
                case ob::EventType::StateChanged: break;  // not on a market-data feed
            }
        }
        if (replaced != 0 && !replacement_rested) {
            w.del(cfg.locate, tick(), replaced);  // the old order still went
            ++sum.deletes;
        }
        exchange.sink().events.clear();
    };

    // Start of day: the administrative messages a real file opens with, and
    // a second symbol so the replay's filter has something to ignore.
    w.system_event(tick(), 'O');
    w.directory(cfg.locate, tick(), cfg.symbol);
    w.directory(other, tick(), "OTHER");
    w.trading_action(cfg.locate, tick(), cfg.symbol, 'T');
    w.trading_action(other, tick(), "OTHER", 'T');
    w.system_event(tick(), 'S');

    const auto clamp = [hi](ob::Price p) { return p < 1 ? 1 : (p > hi ? hi : p); };
    const auto quantity = [&]() -> ob::Quantity {
        return rnd(5) == 0 ? 1 + rnd(99) : 100 * (1 + rnd(8));
    };
    // A price that rests: at or behind the same side's touch, never through
    // the other side's.
    const auto passive_price = [&](Side side) {
        const auto bid = exchange.best_bid();
        const auto ask = exchange.best_ask();
        const ob::Price back = static_cast<ob::Price>(rnd(4) == 0 ? rnd(25) : rnd(5));
        if (side == Side::Buy) {
            const ob::Price top = ask ? *ask - 1 : (bid ? *bid + 1 : cfg.open_ticks - 1);
            return clamp(top - back);
        }
        const ob::Price top = bid ? *bid + 1 : (ask ? *ask - 1 : cfg.open_ticks + 1);
        return clamp(top + back);
    };

    for (std::size_t i = 0; i < cfg.operations; ++i) {
        if (i == cfg.operations / 10) {
            w.system_event(tick(), 'Q');  // market hours begin
        }
        // Keep the book a realistic size: refill it when it runs thin, and
        // turn new passive orders into deletes once it is deep.
        const bool thin = ids.size() < 40;
        const bool deep = ids.size() > 6000;
        const std::uint64_t roll = deep ? 50 + rnd(50) : rnd(100);
        if (roll < 50 || thin) {  // passive order
            const Side side = rnd(2) == 0 ? Side::Buy : Side::Sell;
            exchange.submit(next_ref++, side, OrderType::Limit, passive_price(side),
                            quantity());
            publish(0);
        } else if (roll < 68) {  // delete
            exchange.cancel(ids[rnd(ids.size())]);
            publish(0);
        } else if (roll < 76) {  // partial cancel
            const ob::OrderId id = ids[rnd(ids.size())];
            const Rest& r = rest[id];
            if (r.qty > 1) {
                exchange.modify(id, r.price, 1 + rnd(r.qty - 1));
                publish(0);
            }
        } else if (roll < 84) {  // cancel-replace to a new resting price
            const ob::OrderId id = ids[rnd(ids.size())];
            const Side side = rest[id].side;
            exchange.cancel(id);
            const ob::Price p = passive_price(side);
            exchange.submit(next_ref++, side, OrderType::Limit, p, quantity());
            publish(id);
        } else if (roll < 97) {  // marketable order
            const Side side = rnd(2) == 0 ? Side::Buy : Side::Sell;
            const auto touch =
                side == Side::Buy ? exchange.best_ask() : exchange.best_bid();
            if (touch) {
                const ob::Price through = static_cast<ob::Price>(rnd(3));
                const ob::Price limit =
                    clamp(side == Side::Buy ? *touch + through : *touch - through);
                exchange.submit(next_ref++, side,
                                rnd(5) < 2 ? OrderType::IOC : OrderType::Limit, limit,
                                quantity() * (1 + rnd(3)));
                publish(0);
            }
        } else if (roll < 99) {  // a non-displayed order trades: P, no book change
            w.trade(cfg.locate, tick(), rnd(2) == 0,
                    static_cast<std::uint32_t>(quantity()), cfg.symbol,
                    price_units(cfg.open_ticks), next_match++);
        } else {  // the other symbol; its references overlap nothing here
            w.add(other, tick(), next_ref++, rnd(2) == 0, 100, "OTHER",
                  price_units(cfg.open_ticks));
        }
    }

    w.system_event(tick(), 'M');
    w.system_event(tick(), 'E');
    w.system_event(tick(), 'C');
    sum.resting_at_end = exchange.order_count();
    return sum;
}

}  // namespace obfeed
