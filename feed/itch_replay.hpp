#pragma once

// Applies one symbol's ITCH messages to a book and checks each execution
// against what the book would have done. DECISIONS.md 016.
//
// ITCH is the exchange's output. It says which resting order was executed,
// not what the incoming order was, so the check runs the other way round:
// before applying an execution, ask the book whether that order is first in
// line at the best price. If it is, send an opposite-side IOC for the
// executed quantity and require the engine to report exactly that fill. If
// it is not, count a divergence and apply the exchange's outcome as a
// reduction, so the book stays in step with the feed either way.
//
// Everything sent to the book goes through its public interface and can be
// recorded as a list of commands, which any of the three books can then run.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include "itch.hpp"
#include "ob/events.hpp"
#include "ob/types.hpp"

namespace obfeed {

// One call on a book's interface.
struct Command {
    enum class Kind : std::uint8_t { Submit, Cancel, Modify };
    Kind kind{Kind::Submit};
    ob::Side side{ob::Side::Buy};
    ob::OrderType type{ob::OrderType::Limit};
    ob::OrderId id{0};
    ob::Price price{0};
    ob::Quantity qty{0};
};

template <typename Book>
void apply(Book& book, const Command& c) {
    switch (c.kind) {
        case Command::Kind::Submit:
            book.submit(c.id, c.side, c.type, c.price, c.qty);
            break;
        case Command::Kind::Cancel: book.cancel(c.id); break;
        case Command::Kind::Modify: book.modify(c.id, c.price, c.qty); break;
    }
}

struct ReplayConfig {
    itch::Symbol symbol{itch::symbol_from("")};
    // ITCH Price(4) units in one book tick: 100 is one cent.
    std::uint32_t units_per_tick{100};
    // The book's geometry. The replay needs it to know which prices the book
    // can hold; construct the book with the same three numbers.
    ob::Price base{0};
    std::size_t num_ticks{std::size_t{1} << 18};
    std::size_t capacity{std::size_t{1} << 18};
    std::size_t divergences_kept{20};
};

enum class DivergenceKind : std::uint8_t {
    NotBestPrice,     // the exchange executed an order behind a better price
    NotFrontOfQueue,  // right price, but another order is ahead of it
    EngineMismatch,   // first in line, yet the engine reported something else
};

[[nodiscard]] constexpr const char* name_of(DivergenceKind k) noexcept {
    switch (k) {
        case DivergenceKind::NotBestPrice: return "not at the best price";
        case DivergenceKind::NotFrontOfQueue: return "not first in line";
        case DivergenceKind::EngineMismatch: return "engine reported a different fill";
    }
    return "?";
}

struct Divergence {
    std::uint64_t timestamp{0};  // nanoseconds since midnight
    std::uint64_t ref{0};
    DivergenceKind kind{DivergenceKind::NotBestPrice};
    ob::Price price{0};                // the executed order's price, in ticks
    std::optional<ob::Price> best;     // best price on its side at the time
    std::optional<ob::OrderId> front;  // who the book had first in line
};

struct ExecutionCounts {
    std::uint64_t checked{0};  // executions of an order that is on the book
    std::uint64_t matched{0};  // ...that was first in line, same fill reported
    std::uint64_t not_best_price{0};
    std::uint64_t not_front{0};
    std::uint64_t shares{0};
    std::uint64_t shares_matched{0};
};

// What is known about the "not first in line" executions: the order the
// exchange executed, and the order the book had ahead of it. "Early" means it
// joined the book before the market-open system event. A replace is a cancel
// and a new order here, so it always goes to the back of its queue; if the
// exchange does otherwise for some replaces, these counters are where it
// would show.
struct NotFrontDetail {
    // The executed order has a lower reference number than the order the
    // book had first. NASDAQ assigns references as orders are received, so
    // this means the exchange had it earlier though the feed showed it later.
    std::uint64_t executed_ref_lower{0};
    // ...and lower than every other order resting at its price: ranked by
    // reference instead of by position in the feed, it would have been first.
    std::uint64_t executed_ref_lowest_at_price{0};
    std::uint64_t executed_from_replace{0};
    std::uint64_t executed_from_replace_same_price{0};
    std::uint64_t executed_early{0};
    std::uint64_t front_from_replace{0};
    std::uint64_t front_from_replace_same_price{0};
    std::uint64_t front_early{0};
};

inline constexpr std::size_t kHalfHours = 48;
[[nodiscard]] constexpr std::size_t half_hour_of(
    std::uint64_t ns_since_midnight) noexcept {
    const std::uint64_t i = ns_since_midnight / (30ULL * 60ULL * 1'000'000'000ULL);
    return i < kHalfHours ? static_cast<std::size_t>(i) : kHalfHours - 1;
}

struct ReplayStats {
    // Messages for the chosen symbol, by type.
    std::uint64_t adds{0};                 // A and F
    std::uint64_t executed{0};             // E
    std::uint64_t executed_with_price{0};  // C
    std::uint64_t cancels{0};              // X
    std::uint64_t deletes{0};              // D
    std::uint64_t replaces{0};             // U
    std::uint64_t hidden_trades{0};        // P: never on the book
    std::uint64_t trading_actions{0};      // H

    // What happened to each order entering the book (A, F, new side of U).
    std::uint64_t rested{0};
    std::uint64_t parked_crossing{0};     // would have traded on arrival
    std::uint64_t parked_off_tick{0};     // price is not a whole tick
    std::uint64_t parked_out_of_band{0};  // price outside the book's range
    std::uint64_t parked_book_full{0};
    std::uint64_t invalid{0};  // zero shares, zero or reserved reference
    std::uint64_t duplicate_ref{0};

    // E messages against orders on the book: the check this file exists for.
    ExecutionCounts all;
    ExecutionCounts regular_hours;  // between system events Q and M
    std::array<std::uint64_t, kHalfHours> checked_by_half_hour{};
    std::array<std::uint64_t, kHalfHours> not_front_by_half_hour{};
    NotFrontDetail not_front_detail;

    std::uint64_t non_printable{0};    // C marked as part of a later bulk print
    std::uint64_t executed_parked{0};  // E or C against a parked order
    std::uint64_t unknown_ref{0};      // a message naming an order never added
    std::uint64_t overfill{0};  // executed or cancelled more than was open
    std::uint64_t engine_mismatch{0};  // events other than the ones expected

    std::uint64_t commands{0};  // calls made on the book
    std::size_t max_resting{0};
};

// `Book` is any of the three books with ob::VectorSink as its sink: the
// replay reads the events of each call from book.sink().events.
template <typename Book>
class ItchReplay {
public:
    // Ids for the synthetic takers. ITCH order references count up from
    // small numbers; the top bit keeps the two apart.
    static constexpr ob::OrderId kTakerBase = ob::OrderId{1} << 63;

    ItchReplay(Book& book, const ReplayConfig& cfg, std::vector<Command>* log = nullptr)
        : book_(book), cfg_(cfg), log_(log) {}

    // Takes every message of the file; other symbols' are ignored. Safe for
    // any (message, length): a message whose length is not the specified
    // one for its type is skipped without being read.
    void on_message(const itch::Byte* m, std::size_t len) {
        if (len == 0 || len != itch::message_length(m[0])) {
            return;
        }
        switch (m[0]) {
            case 'S': {
                const char code = itch::decode_system_event(m).code;
                if (code == 'Q') {
                    market_open_ = true;
                    seen_open_ = true;
                } else if (code == 'M') {
                    market_open_ = false;
                }
                return;
            }
            case 'R': {
                const itch::StockDirectory d = itch::decode_directory(m);
                if (d.stock == cfg_.symbol) {
                    locate_ = d.locate;
                    have_locate_ = true;
                }
                return;
            }
            case 'A':
            case 'F':
            case 'E':
            case 'C':
            case 'X':
            case 'D':
            case 'U':
            case 'P':
            case 'H': break;
            default: return;
        }
        if (!have_locate_ || itch::locate_of(m) != locate_) {
            return;
        }
        switch (m[0]) {
            case 'A':
            case 'F': {
                const itch::AddOrder a = itch::decode_add(m);
                ++stats_.adds;
                place(a.ref, a.buy, a.shares, a.price);
                break;
            }
            case 'E': on_executed(itch::decode_executed(m)); break;
            case 'C': on_executed_with_price(itch::decode_executed_with_price(m)); break;
            case 'X': on_cancel(itch::decode_cancel(m)); break;
            case 'D': on_delete(itch::decode_delete(m)); break;
            case 'U': on_replace(itch::decode_replace(m)); break;
            case 'P': ++stats_.hidden_trades; break;
            case 'H': ++stats_.trading_actions; break;
            default: break;
        }
    }

    [[nodiscard]] const ReplayStats& stats() const noexcept { return stats_; }
    [[nodiscard]] const std::vector<Divergence>& divergences() const noexcept {
        return divergences_;
    }
    [[nodiscard]] bool symbol_seen() const noexcept { return have_locate_; }
    [[nodiscard]] std::size_t parked() const noexcept { return parked_; }

    // The end-of-run check: the book must hold exactly the orders the feed
    // says are open, each with the quantity the feed says it has. Returns
    // nullptr if so, else what is wrong.
    [[nodiscard]] const char* reconcile() const {
        if (const char* bad = book_.validate()) {
            return bad;
        }
        std::size_t on_book = 0;
        for (const auto& [ref, o] : orders_) {
            if (o.parked) {
                continue;
            }
            ++on_book;
            const std::optional<ob::Quantity> open = book_.open_quantity(ref);
            if (!open || *open != o.qty) {
                return "an order's open quantity differs from the feed's";
            }
        }
        if (on_book != book_.order_count()) {
            return "the book holds orders the feed does not";
        }
        return nullptr;
    }

private:
    struct Open {
        std::uint32_t price;  // as on the wire
        std::uint32_t qty;
        bool buy;
        bool parked;              // known to the replay, not on the book
        bool from_replace{false};  // the new side of a U message
        bool same_price{false};    // ...that kept the old order's price
        bool early{false};         // joined before the market-open event
    };
    using Orders = std::unordered_map<std::uint64_t, Open>;

    [[nodiscard]] static ob::Side side_of(const Open& o) noexcept {
        return o.buy ? ob::Side::Buy : ob::Side::Sell;
    }
    [[nodiscard]] ob::Price ticks_of(const Open& o) const noexcept {
        return static_cast<ob::Price>(o.price / cfg_.units_per_tick);
    }

    void send(const Command& c) {
        book_.sink().events.clear();
        apply(book_, c);
        ++stats_.commands;
        if (log_ != nullptr) {
            log_->push_back(c);
        }
    }
    [[nodiscard]] bool emitted(std::span<const ob::Event> want) const {
        const std::vector<ob::Event>& got = book_.sink().events;
        if (got.size() != want.size()) {
            return false;
        }
        for (std::size_t i = 0; i < want.size(); ++i) {
            if (!(got[i] == want[i])) {
                return false;
            }
        }
        return true;
    }
    void expect(const ob::Event& want) {
        if (!emitted(std::span<const ob::Event>(&want, 1))) {
            ++stats_.engine_mismatch;
        }
    }

    // A new order: onto the book if a continuous book can hold it there.
    void place(std::uint64_t ref, bool buy, std::uint32_t shares, std::uint32_t price) {
        if (ref == 0 || ref >= kTakerBase || shares == 0) {
            ++stats_.invalid;
            return;
        }
        const auto [it, fresh] = orders_.try_emplace(ref, Open{price, shares, buy, true});
        if (!fresh) {
            ++stats_.duplicate_ref;
            return;
        }
        it->second.early = !seen_open_;
        ++parked_;
        if (price % cfg_.units_per_tick != 0) {
            ++stats_.parked_off_tick;
            return;
        }
        const ob::Price p = ticks_of(it->second);
        if (p < cfg_.base || p >= cfg_.base + static_cast<ob::Price>(cfg_.num_ticks)) {
            ++stats_.parked_out_of_band;
            return;
        }
        const ob::Side side = side_of(it->second);
        const std::optional<ob::Price> opposite =
            buy ? book_.best_ask() : book_.best_bid();
        if (opposite && ob::is_better_or_equal(side, p, *opposite)) {
            ++stats_.parked_crossing;
            return;
        }
        if (book_.order_count() >= cfg_.capacity) {
            ++stats_.parked_book_full;
            return;
        }
        send({Command::Kind::Submit, side, ob::OrderType::Limit, ref, p, shares});
        if (!emitted(std::array{ob::Event::accepted(ref, side, p, shares)})) {
            ++stats_.engine_mismatch;
            return;  // stays parked: the engine did not rest it
        }
        it->second.parked = false;
        --parked_;
        ++stats_.rested;
        if (book_.order_count() > stats_.max_resting) {
            stats_.max_resting = book_.order_count();
        }
    }

    // Removes `n` shares of a booked order the way the exchange says it
    // happened, without asking the matcher.
    void take_from_book(std::uint64_t ref, const Open& o, std::uint32_t n) {
        const ob::Side side = side_of(o);
        const ob::Price p = ticks_of(o);
        if (n == o.qty) {
            send({Command::Kind::Cancel, side, ob::OrderType::Limit, ref, p, 0});
            expect(ob::Event::cancelled(ref, side, p, o.qty));
        } else {
            const ob::Quantity left = o.qty - n;
            send({Command::Kind::Modify, side, ob::OrderType::Limit, ref, p, left});
            expect(ob::Event::reduced(ref, side, p, left));
        }
    }

    // Finds the order a message names and clamps the quantity to what it
    // has open. Returns end() if there is nothing to do.
    [[nodiscard]] typename Orders::iterator lookup(std::uint64_t ref,
                                                   std::uint32_t& shares) {
        const auto it = orders_.find(ref);
        if (it == orders_.end()) {
            ++stats_.unknown_ref;
            return it;
        }
        if (shares == 0) {
            ++stats_.invalid;
            return orders_.end();
        }
        if (shares > it->second.qty) {
            ++stats_.overfill;
            shares = it->second.qty;
        }
        return it;
    }
    void shrink(typename Orders::iterator it, std::uint32_t n) {
        it->second.qty -= n;
        if (it->second.qty == 0) {
            if (it->second.parked) {
                --parked_;
            }
            orders_.erase(it);
        }
    }
    void note(const Divergence& d) {
        if (divergences_.size() < cfg_.divergences_kept) {
            divergences_.push_back(d);
        }
    }

    void on_executed(const itch::OrderExecuted& m) {
        ++stats_.executed;
        std::uint32_t n = m.shares;
        const auto it = lookup(m.ref, n);
        if (it == orders_.end()) {
            return;
        }
        const Open o = it->second;
        if (o.parked) {
            ++stats_.executed_parked;
            shrink(it, n);
            return;
        }
        const ob::Side side = side_of(o);
        const ob::Price p = ticks_of(o);
        const auto count = [&](auto field, std::uint64_t by) {
            stats_.all.*field += by;
            if (market_open_) {
                stats_.regular_hours.*field += by;
            }
        };
        count(&ExecutionCounts::checked, 1);
        count(&ExecutionCounts::shares, n);
        ++stats_.checked_by_half_hour[half_hour_of(m.timestamp)];

        const std::optional<ob::OrderId> front = book_.front_order(side);
        if (front && *front == m.ref) {
            const ob::OrderId taker = kTakerBase + takers_++;
            const ob::Side taker_side = ob::opposite(side);
            send({Command::Kind::Submit, taker_side, ob::OrderType::IOC, taker, p, n});
            const std::array want{
                ob::Event::trade(taker, m.ref, taker_side, p, n),
                ob::Event::done(taker, taker_side, p, 0, ob::EndReason::Filled)};
            if (emitted(want)) {
                count(&ExecutionCounts::matched, 1);
                count(&ExecutionCounts::shares_matched, n);
            } else {
                ++stats_.engine_mismatch;
                note({m.timestamp, m.ref, DivergenceKind::EngineMismatch, p, p, front});
            }
        } else {
            const std::optional<ob::Price> best =
                o.buy ? book_.best_bid() : book_.best_ask();
            const bool at_best = best && *best == p;
            count(
                at_best ? &ExecutionCounts::not_front : &ExecutionCounts::not_best_price,
                1);
            note(
                {m.timestamp, m.ref,
                 at_best ? DivergenceKind::NotFrontOfQueue : DivergenceKind::NotBestPrice,
                 p, best, front});
            if (at_best) {
                describe_not_front(m.timestamp, m.ref, o, front);
            }
            take_from_book(m.ref, o, n);
        }
        shrink(it, n);
    }

    void describe_not_front(std::uint64_t timestamp, std::uint64_t ref,
                            const Open& executed, std::optional<ob::OrderId> front) {
        ++stats_.not_front_by_half_hour[half_hour_of(timestamp)];
        NotFrontDetail& d = stats_.not_front_detail;
        d.executed_from_replace += executed.from_replace ? 1 : 0;
        d.executed_from_replace_same_price += executed.same_price ? 1 : 0;
        d.executed_early += executed.early ? 1 : 0;
        if (!front) {
            return;
        }
        d.executed_ref_lower += ref < *front ? 1 : 0;
        bool lowest = true;
        for (const auto& [other_ref, other] : orders_) {
            if (other_ref < ref && !other.parked && other.buy == executed.buy &&
                other.price == executed.price) {
                lowest = false;
                break;
            }
        }
        d.executed_ref_lowest_at_price += lowest ? 1 : 0;
        if (const auto f = orders_.find(*front); f != orders_.end()) {
            d.front_from_replace += f->second.from_replace ? 1 : 0;
            d.front_from_replace_same_price += f->second.same_price ? 1 : 0;
            d.front_early += f->second.early ? 1 : 0;
        }
    }

    // An execution at a price other than the order's own: an auction cross,
    // mostly. A continuous matcher cannot produce it (a fill is always at the
    // resting order's price), so it is applied and counted, not checked.
    void on_executed_with_price(const itch::OrderExecutedWithPrice& m) {
        ++stats_.executed_with_price;
        if (!m.printable) {
            ++stats_.non_printable;
        }
        std::uint32_t n = m.shares;
        const auto it = lookup(m.ref, n);
        if (it == orders_.end()) {
            return;
        }
        if (it->second.parked) {
            ++stats_.executed_parked;
        } else {
            take_from_book(m.ref, it->second, n);
        }
        shrink(it, n);
    }

    void on_cancel(const itch::OrderCancel& m) {
        ++stats_.cancels;
        std::uint32_t n = m.shares;
        const auto it = lookup(m.ref, n);
        if (it == orders_.end()) {
            return;
        }
        if (!it->second.parked) {
            take_from_book(m.ref, it->second, n);
        }
        shrink(it, n);
    }

    void remove(typename Orders::iterator it) {
        if (!it->second.parked) {
            take_from_book(it->first, it->second, it->second.qty);
        }
        shrink(it, it->second.qty);
    }

    void on_delete(const itch::OrderDelete& m) {
        ++stats_.deletes;
        const auto it = orders_.find(m.ref);
        if (it == orders_.end()) {
            ++stats_.unknown_ref;
            return;
        }
        remove(it);
    }

    // The old reference dies and a new order takes its place at the back of
    // its new level. Side is not in the message: it is the old order's.
    void on_replace(const itch::OrderReplace& m) {
        ++stats_.replaces;
        const auto it = orders_.find(m.original_ref);
        if (it == orders_.end()) {
            ++stats_.unknown_ref;
            return;
        }
        const bool buy = it->second.buy;
        const std::uint32_t old_price = it->second.price;
        remove(it);
        place(m.new_ref, buy, m.shares, m.price);
        if (const auto fresh = orders_.find(m.new_ref); fresh != orders_.end()) {
            fresh->second.from_replace = true;
            fresh->second.same_price = m.price == old_price;
        }
    }

    Book& book_;
    ReplayConfig cfg_;
    std::vector<Command>* log_;
    Orders orders_;
    std::vector<Divergence> divergences_;
    ReplayStats stats_;
    std::size_t parked_{0};
    std::uint64_t takers_{0};
    std::uint16_t locate_{0};
    bool have_locate_{false};
    bool market_open_{false};
    bool seen_open_{false};
};

}  // namespace obfeed
