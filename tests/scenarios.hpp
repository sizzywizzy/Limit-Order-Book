#pragma once

// The unit scenario set, engine-generic. One definition, three consumers:
// the Catch2 basic layer runs it per engine with REQUIRE, the standalone
// runner runs it with its own reporter, and the differential layer gets it
// for free because every scenario here is also reachable by the generator.
//
// Each scenario asserts on the emitted event stream — not just final state —
// because two engines can agree on where they end up and disagree about how
// they got there.

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "harness.hpp"
#include "ob/book_fast.hpp"
#include "ob/book_naive.hpp"
#include "ob/events.hpp"
#include "ob/instrument.hpp"
#include "ob/types.hpp"

namespace obtest {

template <typename Book>
struct Fixture {
    Book book;
    explicit Fixture(std::size_t capacity = 64)
        : book(100, 64, capacity) {}  // prices 100..163

    std::vector<ob::Event> take() {
        std::vector<ob::Event> evs = std::move(book.sink().events);
        book.sink().events.clear();
        return evs;
    }
};

inline std::string diff_events(const std::vector<ob::Event>& got,
                               const std::vector<ob::Event>& want) {
    if (got == want) {
        return {};
    }
    std::string s = "got " + std::to_string(got.size()) + " events, want " +
                    std::to_string(want.size());
    const std::size_t n = got.size() < want.size() ? got.size() : want.size();
    for (std::size_t i = 0; i <= n; ++i) {
        const std::string g = i < got.size() ? to_string(got[i]) : "<none>";
        const std::string w = i < want.size() ? to_string(want[i]) : "<none>";
        if (i == n || g != w) {
            s += "; event " + std::to_string(i) + ": got " + g + ", want " + w;
            break;
        }
    }
    return s;
}

// `check(ok, description)` is called once per assertion.
template <typename Book, typename CheckFn>
void unit_scenarios(CheckFn&& check, const char* engine) {
    using ob::EndReason;
    using ob::Event;
    using ob::OrderType;
    using ob::RejectReason;
    using ob::Side;
    using ob::StpPolicy;
    using ob::TradingState;

    const auto name = [engine](const char* what) {
        return std::string(engine) + ": " + what;
    };
    const auto check_events = [&](Fixture<Book>& f, const std::vector<Event>& want,
                                  const char* what) {
        const std::string err = diff_events(f.take(), want);
        check(err.empty(), name(what) + (err.empty() ? "" : (": " + err)));
    };

    {  // empty book
        Fixture<Book> f;
        check(!f.book.best_bid() && !f.book.best_ask() && f.book.order_count() == 0,
              name("empty book has no best prices"));
    }
    {  // passive add rests and is queryable
        Fixture<Book> f;
        f.book.submit(1, Side::Buy, OrderType::Limit, 110, 5);
        check_events(f, {Event::accepted(1, Side::Buy, 110, 5)},
                     "passive add emits Accepted");
        check(f.book.best_bid() == std::optional<ob::Price>(110) &&
                  f.book.quantity_at(Side::Buy, 110) == 5 &&
                  f.book.open_quantity(1) == std::optional<ob::Quantity>(5),
              name("passive add is queryable"));
    }
    {  // FIFO priority within a level
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 4);
        f.book.submit(2, Side::Sell, OrderType::Limit, 120, 4);
        f.take();
        f.book.submit(3, Side::Buy, OrderType::Limit, 120, 6);
        check_events(
            f,
            {Event::trade(3, 1, Side::Buy, 120, 4), Event::trade(3, 2, Side::Buy, 120, 2),
             Event::done(3, Side::Buy, 120, 0, EndReason::Filled)},
            "same-price makers fill in arrival order");
        check(f.book.open_quantity(2) == std::optional<ob::Quantity>(2),
              name("second maker keeps its residual"));
    }
    {  // price priority across levels, and Accepted comes after trades
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 125, 3);
        f.book.submit(2, Side::Sell, OrderType::Limit, 123, 3);
        f.take();
        f.book.submit(3, Side::Buy, OrderType::Limit, 125, 8);
        check_events(
            f,
            {Event::trade(3, 2, Side::Buy, 123, 3), Event::trade(3, 1, Side::Buy, 125, 3),
             Event::accepted(3, Side::Buy, 125, 2)},
            "better-priced maker fills first; residual rests last");
        check(f.book.best_bid() == std::optional<ob::Price>(125) && !f.book.best_ask(),
              name("aggressor residual becomes the new best bid"));
    }
    {  // exact level consumption removes the level
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 6);
        f.book.submit(2, Side::Sell, OrderType::Limit, 121, 5);
        f.take();
        f.book.submit(3, Side::Buy, OrderType::Limit, 120, 6);
        f.take();
        check(f.book.best_ask() == std::optional<ob::Price>(121) &&
                  f.book.quantity_at(Side::Sell, 120) == 0,
              name("exactly consumed level disappears from best price"));
    }
    {  // market order sweeps and its residual is discarded
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 2);
        f.book.submit(2, Side::Sell, OrderType::Limit, 121, 2);
        f.take();
        f.book.submit(3, Side::Buy, OrderType::Market, 0, 10);
        check_events(
            f,
            {Event::trade(3, 1, Side::Buy, 120, 2), Event::trade(3, 2, Side::Buy, 121, 2),
             Event::done(3, Side::Buy, 0, 6, EndReason::Expired)},
            "market order sweeps the side, then Done with the rest");
        check(f.book.order_count() == 0 && !f.book.open_quantity(3),
              name("market residual never rests"));
    }
    {  // market order into an empty side ends with Done, not silence
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Market, 0, 5);
        check_events(f, {Event::done(1, Side::Sell, 0, 5, EndReason::Expired)},
                     "market into an empty book is Done with nothing filled");
    }
    {  // IOC fills what it can, discards the rest
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 3);
        f.take();
        f.book.submit(2, Side::Buy, OrderType::IOC, 121, 8);
        check_events(f,
                     {Event::trade(2, 1, Side::Buy, 120, 3),
                      Event::done(2, Side::Buy, 121, 5, EndReason::Expired)},
                     "IOC fills available quantity, then Done with the rest");
        check(f.book.order_count() == 0, name("IOC residual is discarded"));
    }
    {  // FOK: unfillable rejects before any fill; fillable fills exactly
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 3);
        f.book.submit(2, Side::Sell, OrderType::Limit, 121, 3);
        f.take();
        f.book.submit(3, Side::Buy, OrderType::FOK, 120, 5);
        check_events(f,
                     {Event::rejected(3, Side::Buy, RejectReason::FokUnfillable, 120, 5)},
                     "FOK beyond available quantity is rejected whole");
        check(f.book.quantity_at(Side::Sell, 120) == 3,
              name("rejected FOK leaves the book untouched"));
        f.book.submit(4, Side::Buy, OrderType::FOK, 121, 6);
        check_events(
            f,
            {Event::trade(4, 1, Side::Buy, 120, 3), Event::trade(4, 2, Side::Buy, 121, 3),
             Event::done(4, Side::Buy, 121, 0, EndReason::Filled)},
            "FOK within available quantity fills completely");
    }
    {  // cancel, then cancel again
        Fixture<Book> f;
        f.book.submit(1, Side::Buy, OrderType::Limit, 110, 5);
        f.take();
        f.book.cancel(1);
        check_events(f, {Event::cancelled(1, Side::Buy, 110, 5)},
                     "cancel emits Cancelled with remaining quantity");
        check(f.book.order_count() == 0 && !f.book.best_bid(),
              name("cancelled order leaves the book"));
        f.book.cancel(1);
        check_events(f, {Event::rejected(1, Side::Buy, RejectReason::UnknownOrder, 0, 0)},
                     "cancelling a non-existent order is rejected");
    }
    {  // boundary rejections
        Fixture<Book> f;
        f.book.submit(0, Side::Buy, OrderType::Limit, 110, 5);
        check_events(f, {Event::rejected(0, Side::Buy, RejectReason::InvalidId, 110, 5)},
                     "id zero is rejected");
        f.book.submit(1, Side::Buy, OrderType::Limit, 110, 0);
        check_events(f,
                     {Event::rejected(1, Side::Buy, RejectReason::ZeroQuantity, 110, 0)},
                     "zero quantity is rejected");
        f.book.submit(1, Side::Buy, OrderType::Limit, 99, 5);
        check_events(
            f, {Event::rejected(1, Side::Buy, RejectReason::PriceOutOfRange, 99, 5)},
            "price below the band is rejected");
        f.book.submit(1, Side::Buy, OrderType::Limit, 164, 5);
        check_events(
            f, {Event::rejected(1, Side::Buy, RejectReason::PriceOutOfRange, 164, 5)},
            "price above the band is rejected");
        f.book.submit(1, Side::Buy, OrderType::Limit, 163, 5);
        check_events(f, {Event::accepted(1, Side::Buy, 163, 5)},
                     "top band price is accepted");
    }
    {  // duplicate id: rejected while live, reusable after removal
        Fixture<Book> f;
        f.book.submit(1, Side::Buy, OrderType::Limit, 110, 5);
        f.take();
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 5);
        check_events(f,
                     {Event::rejected(1, Side::Sell, RejectReason::DuplicateId, 120, 5)},
                     "live duplicate id is rejected");
        f.book.cancel(1);
        f.take();
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 5);
        check_events(f, {Event::accepted(1, Side::Sell, 120, 5)},
                     "id is reusable after the previous order left the book");
    }
    {  // capacity: resting orders are bounded; matching still works when full
        Fixture<Book> f(2);
        f.book.submit(1, Side::Buy, OrderType::Limit, 110, 5);
        f.book.submit(2, Side::Buy, OrderType::Limit, 111, 5);
        f.take();
        f.book.submit(3, Side::Buy, OrderType::Limit, 112, 5);
        check_events(
            f, {Event::rejected(3, Side::Buy, RejectReason::CapacityExhausted, 112, 5)},
            "limit order into a full book is rejected");
        f.book.submit(4, Side::Sell, OrderType::IOC, 110, 7);
        check_events(f,
                     {Event::trade(4, 2, Side::Sell, 111, 5),
                      Event::trade(4, 1, Side::Sell, 110, 2),
                      Event::done(4, Side::Sell, 110, 0, EndReason::Filled)},
                     "IOC still matches against a full book");
    }
    {  // modify: reduction keeps queue position
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 10);
        f.book.submit(2, Side::Sell, OrderType::Limit, 120, 10);
        f.take();
        f.book.modify(1, 120, 4);
        check_events(f, {Event::reduced(1, Side::Sell, 120, 4)},
                     "quantity reduction emits Reduced");
        f.book.submit(3, Side::Buy, OrderType::Limit, 120, 4);
        check_events(f,
                     {Event::trade(3, 1, Side::Buy, 120, 4),
                      Event::done(3, Side::Buy, 120, 0, EndReason::Filled)},
                     "reduced order keeps its queue position");
    }
    {  // modify: increase loses queue position
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 5);
        f.book.submit(2, Side::Sell, OrderType::Limit, 120, 5);
        f.take();
        f.book.modify(1, 120, 8);
        check_events(f,
                     {Event::cancelled(1, Side::Sell, 120, 5),
                      Event::accepted(1, Side::Sell, 120, 8)},
                     "quantity increase is a cancel-replace");
        f.book.submit(3, Side::Buy, OrderType::Limit, 120, 5);
        check_events(f,
                     {Event::trade(3, 2, Side::Buy, 120, 5),
                      Event::done(3, Side::Buy, 120, 0, EndReason::Filled)},
                     "increased order went to the back of the queue");
    }
    {  // modify: price change can cross immediately
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 121, 5);
        f.book.submit(2, Side::Buy, OrderType::Limit, 119, 5);
        f.take();
        f.book.modify(2, 121, 5);
        check_events(f,
                     {Event::cancelled(2, Side::Buy, 119, 5),
                      Event::trade(2, 1, Side::Buy, 121, 5),
                      Event::done(2, Side::Buy, 121, 0, EndReason::Filled)},
                     "price-modify re-enters as an aggressive order");
    }
    {  // modify to zero cancels; modify unknown rejects
        Fixture<Book> f;
        f.book.submit(1, Side::Buy, OrderType::Limit, 110, 5);
        f.take();
        f.book.modify(1, 110, 0);
        check_events(f, {Event::cancelled(1, Side::Buy, 110, 5)},
                     "modify to zero quantity cancels");
        f.book.modify(9, 110, 5);
        check_events(f,
                     {Event::rejected(9, Side::Buy, RejectReason::UnknownOrder, 110, 5)},
                     "modify of an unknown id is rejected");
    }
    {  // front order: the head of the queue at the best price
        Fixture<Book> f;
        check(!f.book.front_order(Side::Buy) && !f.book.front_order(Side::Sell),
              name("empty book has no front order"));
        f.book.submit(1, Side::Sell, OrderType::Limit, 121, 5);
        f.book.submit(2, Side::Sell, OrderType::Limit, 120, 5);
        f.book.submit(3, Side::Sell, OrderType::Limit, 120, 5);
        f.book.submit(4, Side::Buy, OrderType::Limit, 110, 5);
        check(f.book.front_order(Side::Sell) == std::optional<ob::OrderId>(2) &&
                  f.book.front_order(Side::Buy) == std::optional<ob::OrderId>(4),
              name("front order is first in line at the best price"));
        f.book.cancel(2);
        check(f.book.front_order(Side::Sell) == std::optional<ob::OrderId>(3),
              name("front order moves up when the head leaves"));
    }
    {  // self-trade prevention, cancel newest (the default)
        Fixture<Book> f;
        check(f.book.stp_policy() == StpPolicy::CancelNewest,
              name("default self-trade policy is cancel newest"));
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 2);     // no owner
        f.book.submit(2, Side::Sell, OrderType::Limit, 120, 5, 7);  // owner 7
        check_events(f,
                     {Event::accepted(1, Side::Sell, 120, 2),
                      Event::accepted(2, Side::Sell, 120, 5, 7)},
                     "Accepted carries the owner");
        f.book.submit(3, Side::Buy, OrderType::Limit, 121, 6, 7);
        check_events(f,
                     {Event::trade(3, 1, Side::Buy, 120, 2),
                      Event::done(3, Side::Buy, 121, 4, EndReason::SelfTrade)},
                     "taker stops at its own resting order; earlier fills stand");
        check(f.book.open_quantity(2) == std::optional<ob::Quantity>(5) &&
                  !f.book.open_quantity(3) && !f.book.best_bid(),
              name("stopped taker does not rest; own maker is untouched"));
        f.book.submit(4, Side::Buy, OrderType::Limit, 120, 5, 8);
        check_events(f,
                     {Event::trade(4, 2, Side::Buy, 120, 5),
                      Event::done(4, Side::Buy, 120, 0, EndReason::Filled)},
                     "different owners trade normally");
    }
    {  // self-trade prevention, cancel oldest
        Fixture<Book> f;
        f.book.set_stp_policy(StpPolicy::CancelOldest);
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 5, 7);
        f.book.submit(2, Side::Sell, OrderType::Limit, 120, 4);
        f.take();
        f.book.submit(3, Side::Buy, OrderType::Limit, 120, 6, 7);
        check_events(f,
                     {Event::cancelled(1, Side::Sell, 120, 5, EndReason::SelfTrade),
                      Event::trade(3, 2, Side::Buy, 120, 4),
                      Event::accepted(3, Side::Buy, 120, 2, 7)},
                     "own resting order is cancelled and matching continues");
        check(!f.book.open_quantity(1) && !f.book.best_ask() &&
                  f.book.best_bid() == std::optional<ob::Price>(120),
              name("cancel-oldest removes the maker and rests the remainder"));
    }
    {  // owner 0 is no owner: two ownerless orders always trade
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 120, 5);
        f.take();
        f.book.submit(2, Side::Buy, OrderType::IOC, 120, 5);
        check_events(f,
                     {Event::trade(2, 1, Side::Buy, 120, 5),
                      Event::done(2, Side::Buy, 120, 0, EndReason::Filled)},
                     "owner 0 is never prevented from trading");
    }
    {  // fill-or-kill counts only what self-trade prevention lets it reach
        const auto build = [](Fixture<Book>& f) {
            f.book.submit(1, Side::Sell, OrderType::Limit, 120, 3);
            f.book.submit(2, Side::Sell, OrderType::Limit, 120, 5, 7);
            f.book.submit(3, Side::Sell, OrderType::Limit, 121, 5);
            f.take();
        };
        Fixture<Book> newest;
        build(newest);
        newest.book.submit(4, Side::Buy, OrderType::FOK, 121, 5, 7);
        check_events(newest,
                     {Event::rejected(4, Side::Buy, RejectReason::FokUnfillable, 121, 5)},
                     "FOK blocked by its own order is rejected whole (cancel newest)");
        check(newest.book.order_count() == 3, name("rejected FOK changes nothing"));

        Fixture<Book> oldest;
        oldest.book.set_stp_policy(StpPolicy::CancelOldest);
        build(oldest);
        oldest.book.submit(4, Side::Buy, OrderType::FOK, 121, 5, 7);
        check_events(oldest,
                     {Event::trade(4, 1, Side::Buy, 120, 3),
                      Event::cancelled(2, Side::Sell, 120, 5, EndReason::SelfTrade),
                      Event::trade(4, 3, Side::Buy, 121, 2),
                      Event::done(4, Side::Buy, 121, 0, EndReason::Filled)},
                     "FOK fills past its own order, which is cancelled (cancel oldest)");
        oldest.book.submit(5, Side::Buy, OrderType::FOK, 121, 9, 7);
        check_events(oldest,
                     {Event::rejected(5, Side::Buy, RejectReason::FokUnfillable, 121, 9)},
                     "FOK does not count its own resting quantity as fillable");
    }
    {  // a modify that re-enters keeps the order's owner
        Fixture<Book> f;
        f.book.submit(1, Side::Sell, OrderType::Limit, 121, 5, 7);
        f.book.submit(2, Side::Buy, OrderType::Limit, 119, 5, 7);
        f.take();
        f.book.modify(2, 121, 5);
        check_events(f,
                     {Event::cancelled(2, Side::Buy, 119, 5),
                      Event::done(2, Side::Buy, 121, 5, EndReason::SelfTrade)},
                     "re-entry after modify is still subject to its owner");
    }
    {  // halted: nothing comes in, orders can still go out
        Fixture<Book> f;
        check(f.book.state() == TradingState::Open, name("a book starts open"));
        f.book.submit(1, Side::Buy, OrderType::Limit, 110, 8);
        f.book.submit(2, Side::Buy, OrderType::Limit, 109, 5);
        f.take();
        f.book.set_state(TradingState::Halted);
        check_events(f, {Event::state_changed(TradingState::Halted)},
                     "halting emits StateChanged");
        f.book.set_state(TradingState::Halted);
        check(f.take().empty() && f.book.state() == TradingState::Halted,
              name("setting the current state again emits nothing"));
        f.book.submit(3, Side::Sell, OrderType::Limit, 120, 5);
        check_events(f, {Event::rejected(3, Side::Sell, RejectReason::Halted, 120, 5)},
                     "limit order is rejected while halted");
        f.book.submit(4, Side::Sell, OrderType::Market, 0, 5);
        check_events(f, {Event::rejected(4, Side::Sell, RejectReason::Halted, 0, 5)},
                     "market order is rejected while halted");
        f.book.modify(1, 110, 6);
        check_events(f, {Event::reduced(1, Side::Buy, 110, 6)},
                     "reduction works while halted");
        f.book.modify(1, 111, 6);
        check_events(f, {Event::rejected(1, Side::Buy, RejectReason::Halted, 111, 6)},
                     "a modify that would re-enter is rejected while halted");
        check(f.book.open_quantity(1) == std::optional<ob::Quantity>(6) &&
                  f.book.best_bid() == std::optional<ob::Price>(110),
              name("the rejected modify leaves the order where it was"));
        f.book.cancel(2);
        check_events(f, {Event::cancelled(2, Side::Buy, 109, 5)},
                     "cancel works while halted");
        f.book.set_state(TradingState::Open);
        check_events(f, {Event::state_changed(TradingState::Open)},
                     "reopening emits StateChanged");
        f.book.submit(5, Side::Sell, OrderType::Limit, 110, 6);
        check_events(f,
                     {Event::trade(5, 1, Side::Sell, 110, 6),
                      Event::done(5, Side::Sell, 110, 0, EndReason::Filled)},
                     "matching resumes after reopening");
    }
    {  // snapshot shape
        Fixture<Book> f;
        f.book.submit(1, Side::Buy, OrderType::Limit, 110, 5);
        f.book.submit(2, Side::Buy, OrderType::Limit, 108, 3);
        f.book.submit(3, Side::Buy, OrderType::Limit, 110, 2);
        f.take();
        std::vector<ob::LevelView> rows(8);
        const std::size_t n = f.book.snapshot(Side::Buy, rows);
        check(n == 2 && rows[0] == ob::LevelView{110, 7, 2} &&
                  rows[1] == ob::LevelView{108, 3, 1},
              name("snapshot is best-first with aggregates"));
    }
    {  // instrument metadata carried, European by construction
        const ob::OptionSeries series{77, 20260925, 24000, ob::OptionRight::Call,
                                      ob::ExerciseStyle::European};
        Book book(series, 100, 64, 16);
        check(book.instrument() == series &&
                  book.instrument().style == ob::ExerciseStyle::European,
              name("book carries its European option series"));
    }
}

// Rebuilding from the event log (DECISIONS.md 015). FastBook only: the
// oracle and the baseline have no replay.
template <typename CheckFn>
void recovery_scenarios(CheckFn&& check) {
    using ob::Event;
    using ob::OrderType;
    using ob::Side;
    using Book = ob::FastBook<ob::VectorSink>;

    {  // a rebuilt book has the same queue order, owners and state
        Fixture<Book> a;
        a.book.submit(1, Side::Sell, OrderType::Limit, 120, 5);
        a.book.submit(2, Side::Sell, OrderType::Limit, 120, 5, 7);
        a.book.submit(3, Side::Sell, OrderType::Limit, 120, 5);
        a.book.modify(1, 120, 9);                          // 1 goes to the back
        a.book.submit(4, Side::Buy, OrderType::IOC, 120, 2);  // partly fills 2
        a.book.set_state(ob::TradingState::Halted);
        const std::vector<Event> log = a.take();

        Fixture<Book> b;
        const std::size_t applied = ob::rebuild(b.book, log);
        check(applied == log.size() && b.book.sink().events.empty(),
              "fast: rebuild applies the whole log and emits nothing");
        check(
            b.book.validate() == nullptr && b.book.state() == ob::TradingState::Halted &&
                b.book.order_count() == 3 && b.book.quantity_at(Side::Sell, 120) == 17 &&
                b.book.front_order(Side::Sell) == std::optional<ob::OrderId>(2),
            "fast: rebuilt book matches the original");

        a.book.set_state(ob::TradingState::Open);
        b.book.set_state(ob::TradingState::Open);
        a.take();
        b.take();
        // Order 2 is first in line and belongs to owner 7: a taker of that
        // owner is stopped only if the rebuild restored the owner.
        a.book.submit(9, Side::Buy, OrderType::IOC, 120, 1, 7);
        b.book.submit(9, Side::Buy, OrderType::IOC, 120, 1, 7);
        const std::vector<Event> stopped = b.take();
        check(stopped == a.take() && stopped.size() == 1 &&
                  stopped[0].end == ob::EndReason::SelfTrade,
              "fast: rebuilt book kept the resting order's owner");
        // Sweeps 2, then 3, and reaches 1 last only if 1 really is at the back.
        a.book.submit(10, Side::Buy, OrderType::IOC, 120, 9);
        b.book.submit(10, Side::Buy, OrderType::IOC, 120, 9);
        const std::vector<Event> got = b.take();
        check(got == a.take() && got.size() == 4 && got[0].maker_id == 2 &&
                  got[1].maker_id == 3 && got[2].maker_id == 1,
              "fast: rebuilt book fills in the original queue order");
    }
    {  // an event that does not fit stops the rebuild at its index
        Fixture<Book> b;
        const std::vector<Event> log = {
            Event::accepted(1, Side::Buy, 110, 5),
            Event::cancelled(2, Side::Buy, 110, 5),  // no such order
            Event::accepted(3, Side::Buy, 111, 5),
        };
        check(ob::rebuild(b.book, log) == 1 && b.book.order_count() == 1 &&
                  b.book.validate() == nullptr,
              "fast: rebuild stops at the first event that does not fit");
    }
    {  // a fill that could not have happened is refused
        Fixture<Book> b;
        const std::vector<Event> log = {
            Event::accepted(1, Side::Sell, 120, 5),
            Event::accepted(2, Side::Sell, 120, 5),
            Event::trade(9, 2, Side::Buy, 120, 5),  // 2 is not first in line
        };
        check(ob::rebuild(b.book, log) == 2 && b.book.order_count() == 2,
              "fast: replay refuses a fill against an order that is not at "
              "the front");
        const std::vector<Event> worse = {
            Event::trade(9, 1, Side::Buy, 120, 6),   // more than it has
            Event::trade(9, 1, Side::Sell, 120, 1),  // same side as the maker
            Event::trade(9, 1, Side::Buy, 121, 1),   // not the maker's price
        };
        bool all_refused = true;
        for (const Event& e : worse) {
            all_refused = all_refused && !b.book.replay(e);
        }
        check(all_refused && b.book.quantity_at(Side::Sell, 120) == 10,
              "fast: replay refuses fills that contradict the book");
    }
}

}  // namespace obtest
