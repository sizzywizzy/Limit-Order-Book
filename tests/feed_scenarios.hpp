#pragma once

// Tests for the ITCH reader and the replay (feed/, DECISIONS.md 016),
// written against the same `check(bool, const std::string&)` callable as
// scenarios.hpp so the standalone runner and the Catch2 layer share them.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "../baseline/book_map.hpp"
#include "../feed/itch.hpp"
#include "../feed/itch_replay.hpp"
#include "../feed/itch_synth.hpp"
#include "../feed/itch_writer.hpp"
#include "ob/book_fast.hpp"
#include "ob/book_naive.hpp"

namespace obtest {

template <typename CheckFn>
void feed_scenarios(CheckFn&& check) {
    namespace itch = obfeed::itch;
    using itch::Byte;
    using ob::Side;
    using FastBook = ob::FastBook<ob::VectorSink>;

    {  // every message type in the 5.0 specification, by length
        struct Row {
            char type;
            std::size_t len;
        };
        const Row rows[] = {{'S', 12}, {'R', 39}, {'H', 25}, {'Y', 20}, {'L', 26},
                            {'V', 35}, {'W', 12}, {'K', 28}, {'J', 35}, {'h', 21},
                            {'A', 36}, {'F', 40}, {'E', 31}, {'C', 36}, {'X', 23},
                            {'D', 19}, {'U', 35}, {'P', 44}, {'Q', 40}, {'B', 19},
                            {'I', 50}, {'N', 20}, {'O', 48}};
        bool ok = true;
        for (const Row& r : rows) {
            ok = ok && itch::message_length(static_cast<Byte>(r.type)) == r.len;
        }
        std::size_t known = 0;
        for (int c = 0; c < 256; ++c) {
            known += itch::message_length(static_cast<Byte>(c)) != 0;
        }
        check(ok && known == 23, "itch: message lengths match the specification");
    }

    {  // what the writer encodes, the reader decodes
        std::vector<Byte> bytes;
        itch::Writer w(bytes);
        const std::uint64_t ts = 0x0000'2A3B'4C5D'6E7Full;  // needs all six bytes
        const std::uint64_t ref = 0x0102'0304'0506'0708ull;
        w.add(513, ts, ref, true, 4'000'000'000u, "ABCDEFGH", 1'999'999'900u);
        w.add_attributed(2, ts + 1, ref + 1, false, 7, "XY", 12345, "MPID");
        w.executed(2, ts + 2, ref, 300, 99);
        w.executed_with_price(2, ts + 3, ref, 5, 100, false, 1234500);
        w.cancel(2, ts + 4, ref, 11);
        w.del(2, ts + 5, ref);
        w.replace(2, ts + 6, ref, ref + 9, 800, 1500000);
        w.system_event(ts + 7, 'Q');
        w.directory(77, ts + 8, "OBSYN");
        w.trading_action(77, ts + 9, "OBSYN", 'H');
        w.trade(2, ts + 10, true, 60, "XY", 1000, 5);

        std::vector<std::string> seen;
        bool ok = true;
        const itch::ScanResult r = itch::scan(bytes, [&](const Byte* m, std::size_t len) {
            ok = ok && len == itch::message_length(m[0]);
            seen.emplace_back(1, static_cast<char>(m[0]));
            switch (m[0]) {
                case 'A': {
                    const itch::AddOrder a = itch::decode_add(m);
                    ok = ok && a.locate == 513 && a.timestamp == ts && a.ref == ref &&
                         a.buy && a.shares == 4'000'000'000u &&
                         a.stock == itch::symbol_from("ABCDEFGH") &&
                         a.price == 1'999'999'900u;
                    break;
                }
                case 'F': {
                    const itch::AddOrder a = itch::decode_add(m);
                    ok = ok && a.locate == 2 && a.ref == ref + 1 && !a.buy &&
                         a.shares == 7 && a.stock == itch::symbol_from("XY") &&
                         a.price == 12345 && m[36] == 'M' && m[39] == 'D';
                    break;
                }
                case 'E': {
                    const itch::OrderExecuted e = itch::decode_executed(m);
                    ok = ok && e.ref == ref && e.shares == 300 && e.match == 99 &&
                         e.timestamp == ts + 2;
                    break;
                }
                case 'C': {
                    const auto c = itch::decode_executed_with_price(m);
                    ok = ok && c.ref == ref && c.shares == 5 && c.match == 100 &&
                         !c.printable && c.price == 1234500;
                    break;
                }
                case 'X': {
                    const itch::OrderCancel x = itch::decode_cancel(m);
                    ok = ok && x.ref == ref && x.shares == 11;
                    break;
                }
                case 'D': ok = ok && itch::decode_delete(m).ref == ref; break;
                case 'U': {
                    const itch::OrderReplace u = itch::decode_replace(m);
                    ok = ok && u.original_ref == ref && u.new_ref == ref + 9 &&
                         u.shares == 800 && u.price == 1500000;
                    break;
                }
                case 'S': ok = ok && itch::decode_system_event(m).code == 'Q'; break;
                case 'R': {
                    const itch::StockDirectory d = itch::decode_directory(m);
                    ok = ok && d.locate == 77 && d.stock == itch::symbol_from("OBSYN");
                    break;
                }
                case 'H': {
                    const itch::TradingAction h = itch::decode_trading_action(m);
                    ok = ok && h.locate == 77 && h.state == 'H';
                    break;
                }
                case 'P': {
                    const itch::Trade t = itch::decode_trade(m);
                    ok = ok && t.shares == 60 && t.price == 1000;
                    break;
                }
                default: ok = false;
            }
        });
        check(ok && r.error == itch::FrameError::None && r.messages == 11 &&
                  r.consumed == bytes.size(),
              "itch: every encoded field decodes to the same value");

        // The same bytes, arriving in pieces of every size, give the same
        // messages: nothing is lost or repeated at a chunk boundary.
        bool chunks_ok = true;
        for (std::size_t chunk = 1; chunk <= 64 && chunks_ok; ++chunk) {
            std::vector<Byte> carry;
            std::vector<std::string> got;
            for (std::size_t at = 0; at < bytes.size(); at += chunk) {
                const std::size_t n = std::min(chunk, bytes.size() - at);
                carry.insert(carry.end(), bytes.begin() + static_cast<long>(at),
                             bytes.begin() + static_cast<long>(at + n));
                const itch::ScanResult part =
                    itch::scan(carry, [&](const Byte* m, std::size_t) {
                        got.emplace_back(1, static_cast<char>(m[0]));
                    });
                chunks_ok = chunks_ok && part.error == itch::FrameError::None;
                carry.erase(carry.begin(),
                            carry.begin() + static_cast<long>(part.consumed));
            }
            chunks_ok = chunks_ok && carry.empty() && got == seen;
        }
        check(chunks_ok, "itch: frames split across reads are reassembled");
    }

    {  // framing errors stop the scan where they are
        std::vector<Byte> bytes;
        itch::Writer w(bytes);
        w.del(1, 5, 42);
        const std::size_t good = bytes.size();
        std::size_t delivered = 0;
        const auto count = [&](const Byte*, std::size_t) { ++delivered; };

        std::vector<Byte> empty = bytes;
        empty.push_back(0);
        empty.push_back(0);
        const itch::ScanResult e = itch::scan(empty, count);
        check(e.error == itch::FrameError::EmptyFrame && e.consumed == good &&
                  delivered == 1,
              "itch: a zero length prefix is an error");

        std::vector<Byte> wrong = bytes;
        const Byte short_add[] = {0, 5, 'A', 0, 0, 0, 0};  // an add is 36 bytes
        wrong.insert(wrong.end(), std::begin(short_add), std::end(short_add));
        itch::Writer(wrong).del(1, 6, 43);
        delivered = 0;
        const itch::ScanResult m = itch::scan(wrong, count);
        check(m.error == itch::FrameError::LengthMismatch && m.consumed == good &&
                  delivered == 1,
              "itch: a known type with the wrong length stops the scan");

        std::vector<Byte> cut(bytes.begin(), bytes.end() - 3);
        delivered = 0;
        const itch::ScanResult c = itch::scan(cut, count);
        check(c.error == itch::FrameError::None && c.consumed == 0 && delivered == 0,
              "itch: an incomplete frame is left for the next read");

        std::vector<Byte> future = bytes;
        const Byte unknown[] = {0, 3, 'z', 1, 2};  // not in the specification
        future.insert(future.end(), std::begin(unknown), std::end(unknown));
        itch::Writer(future).del(1, 7, 44);
        delivered = 0;
        const itch::ScanResult f = itch::scan(future, count);
        check(f.error == itch::FrameError::None && delivered == 3 &&
                  f.consumed == future.size(),
              "itch: an unknown type is passed through by its length");
    }

    // ---- replay ------------------------------------------------------------

    const std::uint16_t loc = 7;
    obfeed::ReplayConfig cfg;
    cfg.symbol = itch::symbol_from("TEST");
    cfg.base = 0;
    cfg.num_ticks = 4096;
    cfg.capacity = 256;

    struct Run {
        FastBook book;
        std::vector<obfeed::Command> log;
        obfeed::ItchReplay<FastBook> replay;
        std::vector<Byte> bytes;
        itch::Writer w;
        std::uint64_t ts{1};
        explicit Run(const obfeed::ReplayConfig& c)
            : book(c.base, c.num_ticks, c.capacity), replay(book, c, &log), w(bytes) {
            w.system_event(ts++, 'O');
            w.directory(7, ts++, "TEST");
            w.directory(8, ts++, "OTHER");
            w.system_event(ts++, 'Q');
        }
        void feed() {
            const itch::ScanResult r = itch::scan(
                bytes,
                [this](const Byte* m, std::size_t len) { replay.on_message(m, len); });
            static_cast<void>(r);
            bytes.clear();
        }
    };
    const std::uint32_t cents = 100;  // wire units in one tick

    {  // an execution of the order first in line goes through the matcher
        Run r(cfg);
        r.w.add(loc, r.ts++, 11, false, 300, "TEST", 1000 * cents);
        r.w.add(loc, r.ts++, 12, false, 200, "TEST", 1000 * cents);
        r.w.add(loc, r.ts++, 13, true, 500, "TEST", 990 * cents);
        r.w.executed(loc, r.ts++, 11, 100, 1);  // partial
        r.w.executed(loc, r.ts++, 11, 200, 2);  // the rest
        r.w.executed(loc, r.ts++, 12, 200, 3);  // now 12 is first
        r.feed();
        const obfeed::ReplayStats& s = r.replay.stats();
        check(s.adds == 3 && s.rested == 3 && s.executed == 3 && s.all.checked == 3 &&
                  s.all.matched == 3 && s.all.shares_matched == 500 &&
                  s.regular_hours.matched == 3 && s.engine_mismatch == 0 &&
                  r.replay.divergences().empty(),
              "replay: executions in price-time order all match the engine");
        check(!r.book.best_ask() && r.book.order_count() == 1 &&
                  r.replay.reconcile() == nullptr,
              "replay: the book follows the feed");
        check(r.log.size() == 6 && r.log[3].type == ob::OrderType::IOC &&
                  r.log[3].side == Side::Buy && r.log[3].qty == 100 &&
                  r.log[3].id >= obfeed::ItchReplay<FastBook>::kTakerBase,
              "replay: each matched execution is sent as an opposite-side IOC");
    }
    {  // the exchange executes an order that is not first in line
        Run r(cfg);
        r.w.add(loc, r.ts++, 11, false, 300, "TEST", 1000 * cents);
        r.w.add(loc, r.ts++, 12, false, 200, "TEST", 1000 * cents);
        r.w.executed(loc, r.ts++, 12, 50, 1);
        r.feed();
        const obfeed::ReplayStats& s = r.replay.stats();
        check(s.all.checked == 1 && s.all.matched == 0 && s.all.not_front == 1 &&
                  r.replay.divergences().size() == 1 &&
                  r.replay.divergences()[0].kind ==
                      obfeed::DivergenceKind::NotFrontOfQueue &&
                  r.replay.divergences()[0].front == std::optional<ob::OrderId>(11),
              "replay: an execution behind the queue's head is a divergence");
        check(r.book.open_quantity(12) == std::optional<ob::Quantity>(150) &&
                  r.book.open_quantity(11) == std::optional<ob::Quantity>(300) &&
                  r.replay.reconcile() == nullptr,
              "replay: after a divergence the book still follows the exchange");
    }
    {  // ...and the report says what is known about the two orders involved
        Run r(cfg);
        r.w.add(loc, r.ts++, 11, false, 300, "TEST", 1000 * cents);
        r.w.add(loc, r.ts++, 12, false, 200, "TEST", 1000 * cents);
        // A replace is a cancel and a new order here, so 21 queues behind 12.
        r.w.replace(loc, r.ts++, 11, 21, 250, 1000 * cents);
        // An exchange that let the replacement keep its place executes 21.
        const std::uint64_t noon = 12ULL * 3600ULL * 1'000'000'000ULL;
        r.w.executed(loc, noon, 21, 50, 1);
        r.feed();
        const obfeed::ReplayStats& s = r.replay.stats();
        const obfeed::NotFrontDetail& d = s.not_front_detail;
        check(s.all.not_front == 1 && d.executed_from_replace == 1 &&
                  d.executed_from_replace_same_price == 1 && d.executed_early == 0 &&
                  d.front_from_replace == 0 && d.front_early == 0 &&
                  d.executed_ref_lower == 0 && d.executed_ref_lowest_at_price == 0,
              "replay: a divergence records which of its orders came from a replace");
        check(obfeed::half_hour_of(noon) == 24 && s.not_front_by_half_hour[24] == 1 &&
                  s.checked_by_half_hour[24] == 1 &&
                  obfeed::half_hour_of(~std::uint64_t{0}) == obfeed::kHalfHours - 1,
              "replay: divergences are counted by half hour of the day");
    }
    {  // an order that joined before the open is marked as early
        FastBook book(cfg.base, cfg.num_ticks, cfg.capacity);
        obfeed::ItchReplay<FastBook> replay(book, cfg);
        std::vector<Byte> bytes;
        itch::Writer w(bytes);
        std::uint64_t ts = 1;
        w.directory(7, ts++, "TEST");
        w.add(7, ts++, 11, false, 300, "TEST", 1000 * cents);  // before Q
        w.system_event(ts++, 'Q');
        w.add(7, ts++, 12, false, 200, "TEST", 1000 * cents);  // after Q
        w.executed(7, ts++, 12, 50, 1);
        static_cast<void>(itch::scan(
            bytes, [&](const Byte* m, std::size_t len) { replay.on_message(m, len); }));
        const obfeed::NotFrontDetail& d = replay.stats().not_front_detail;
        check(replay.stats().all.not_front == 1 && d.front_early == 1 &&
                  d.executed_early == 0 && d.executed_from_replace == 0,
              "replay: a divergence records which of its orders joined before the open");
    }
    {  // an order the exchange received first can reach the feed second
        Run r(cfg);
        r.w.add(loc, r.ts++, 12, false, 200, "TEST", 1000 * cents);
        r.w.add(loc, r.ts++, 11, false, 300, "TEST", 1000 * cents);  // lower reference
        r.w.executed(loc, r.ts++, 11, 300, 1);
        r.feed();
        check(r.replay.stats().all.not_front == 1 &&
                  r.replay.stats().not_front_detail.executed_ref_lower == 1 &&
                  r.replay.stats().not_front_detail.executed_ref_lowest_at_price == 1 &&
                  r.replay.reconcile() == nullptr,
              "replay: a divergence records when the executed order has the lower "
              "reference");
    }
    {  // ...or one that is not at the best price
        Run r(cfg);
        r.w.add(loc, r.ts++, 11, true, 300, "TEST", 990 * cents);
        r.w.add(loc, r.ts++, 12, true, 200, "TEST", 985 * cents);
        r.w.executed(loc, r.ts++, 12, 200, 1);
        r.feed();
        const obfeed::ReplayStats& s = r.replay.stats();
        check(
            s.all.not_best_price == 1 && s.all.matched == 0 &&
                r.replay.divergences()[0].kind == obfeed::DivergenceKind::NotBestPrice &&
                r.replay.divergences()[0].best == std::optional<ob::Price>(990) &&
                !r.book.open_quantity(12) && r.replay.reconcile() == nullptr,
            "replay: an execution behind a better price is a divergence");
    }
    {  // orders a continuous book cannot hold are parked, and still tracked
        Run r(cfg);
        r.w.add(loc, r.ts++, 11, false, 100, "TEST", 1000 * cents);
        r.w.add(loc, r.ts++, 12, true, 100, "TEST", 1001 * cents);      // crosses
        r.w.add(loc, r.ts++, 13, true, 100, "TEST", 990 * cents + 50);  // half a tick
        r.w.add(loc, r.ts++, 14, false, 100, "TEST", 5000 * cents);     // off the band
        r.w.add(loc, r.ts++, 0, true, 100, "TEST", 990 * cents);        // no reference
        r.w.add(loc, r.ts++, 11, true, 100, "TEST", 990 * cents);       // seen before
        r.feed();
        const obfeed::ReplayStats& s = r.replay.stats();
        check(s.rested == 1 && s.parked_crossing == 1 && s.parked_off_tick == 1 &&
                  s.parked_out_of_band == 1 && s.invalid == 1 && s.duplicate_ref == 1 &&
                  r.replay.parked() == 3 && r.book.order_count() == 1,
              "replay: crossing, off-tick and out-of-band orders are parked");
        r.w.executed_with_price(loc, r.ts++, 12, 60, 1, false, 1000 * cents);
        r.w.executed(loc, r.ts++, 12, 40, 2);
        r.w.cancel(loc, r.ts++, 13, 30);
        r.w.del(loc, r.ts++, 14);
        r.w.del(loc, r.ts++, 999);
        r.feed();
        check(s.executed_parked == 2 && s.non_printable == 1 && s.all.checked == 0 &&
                  s.unknown_ref == 1 && r.replay.parked() == 1 &&
                  r.book.order_count() == 1 && s.engine_mismatch == 0 &&
                  r.replay.reconcile() == nullptr,
              "replay: messages against parked orders never reach the book");
    }
    {  // cancel, delete and replace
        Run r(cfg);
        r.w.add(loc, r.ts++, 11, true, 300, "TEST", 990 * cents);
        r.w.add(loc, r.ts++, 12, true, 200, "TEST", 990 * cents);
        r.w.cancel(loc, r.ts++, 11, 100);                  // 11 keeps its place
        r.w.replace(loc, r.ts++, 11, 21, 250, 990 * cents);  // 21 goes to the back
        r.w.add(loc, r.ts++, 13, false, 100, "TEST", 1000 * cents);
        r.w.del(loc, r.ts++, 13);
        r.w.cancel(loc, r.ts++, 12, 900);  // more than it has: all of it
        r.feed();
        const obfeed::ReplayStats& s = r.replay.stats();
        check(s.cancels == 2 && s.replaces == 1 && s.deletes == 1 && s.overfill == 1 &&
                  s.rested == 4 && s.engine_mismatch == 0 && !r.book.best_ask() &&
                  r.book.front_order(Side::Buy) == std::optional<ob::OrderId>(21) &&
                  r.book.open_quantity(21) == std::optional<ob::Quantity>(250) &&
                  r.book.order_count() == 1 && r.replay.reconcile() == nullptr,
              "replay: cancel, delete and replace are applied through the book");
        r.w.replace(loc, r.ts++, 21, 22, 100, 1500 * cents);  // side stays Buy
        r.feed();
        check(r.book.best_bid() == std::optional<ob::Price>(1500) &&
                  !r.book.open_quantity(21),
              "replay: a replace keeps the original order's side");
    }
    {  // an execution at another price is applied, not checked
        Run r(cfg);
        r.w.add(loc, r.ts++, 11, false, 300, "TEST", 1000 * cents);
        r.w.add(loc, r.ts++, 12, false, 200, "TEST", 1001 * cents);
        r.w.executed_with_price(loc, r.ts++, 12, 200, 1, true, 1000 * cents + 50);
        r.w.trade(loc, r.ts++, true, 500, "TEST", 1000 * cents, 2);
        r.w.trading_action(loc, r.ts++, "TEST", 'H');
        r.feed();
        const obfeed::ReplayStats& s = r.replay.stats();
        check(s.executed_with_price == 1 && s.all.checked == 0 && s.hidden_trades == 1 &&
                  s.trading_actions == 1 && r.replay.divergences().empty() &&
                  r.book.order_count() == 1 && r.book.state() == ob::TradingState::Open &&
                  r.replay.reconcile() == nullptr,
              "replay: executions at another price are applied without a check");
    }
    {  // other symbols, and a file with no directory entry for ours
        Run r(cfg);
        r.w.add(8, r.ts++, 11, true, 100, "OTHER", 990 * cents);
        r.w.executed(8, r.ts++, 11, 100, 1);
        r.feed();
        check(r.replay.stats().adds == 0 && r.replay.stats().commands == 0 &&
                  r.book.order_count() == 0 && r.replay.symbol_seen(),
              "replay: another symbol's messages are ignored");

        FastBook book(cfg.base, cfg.num_ticks, cfg.capacity);
        obfeed::ItchReplay<FastBook> none(book, cfg);
        std::vector<Byte> bytes;
        itch::Writer(bytes).add(loc, 1, 11, true, 100, "TEST", 990 * cents);
        const Byte tiny[] = {'A', 0, 7};
        none.on_message(tiny, sizeof tiny);  // wrong length: must not be read
        const itch::ScanResult sr = itch::scan(
            bytes, [&](const Byte* m, std::size_t len) { none.on_message(m, len); });
        check(sr.messages == 1 && !none.symbol_seen() && none.stats().adds == 0,
              "replay: nothing is applied before the symbol's directory entry");
    }
    {  // regular hours are counted apart from the rest of the day
        Run r(cfg);
        r.w.system_event(r.ts++, 'M');
        r.w.add(loc, r.ts++, 11, false, 300, "TEST", 1000 * cents);
        r.w.executed(loc, r.ts++, 11, 100, 1);
        r.feed();
        check(r.replay.stats().all.matched == 1 &&
                  r.replay.stats().regular_hours.checked == 0,
              "replay: executions outside market hours are counted separately");
    }

    {  // a whole synthetic day: reader, writer, replay and all three books
        obfeed::SynthConfig sc;
        sc.seed = 20260815;
        sc.operations = 30000;
        sc.symbol = "OBSYN";
        std::vector<Byte> day;
        const obfeed::SynthSummary made = obfeed::synthesize(sc, day);

        obfeed::ReplayConfig rc;
        rc.symbol = itch::symbol_from("OBSYN");
        rc.num_ticks = sc.num_ticks;
        rc.capacity = sc.capacity;
        FastBook book(rc.base, rc.num_ticks, rc.capacity);
        std::vector<obfeed::Command> log;
        obfeed::ItchReplay<FastBook> replay(book, rc, &log);
        const itch::ScanResult sr = itch::scan(
            day, [&](const Byte* m, std::size_t len) { replay.on_message(m, len); });
        const obfeed::ReplayStats& s = replay.stats();
        check(sr.error == itch::FrameError::None && sr.consumed == day.size() &&
                  sr.messages == made.messages,
              "synthetic day: every frame is read (" + std::to_string(sr.messages) +
                  " messages)");
        check(s.adds == made.adds && s.executed == made.executions &&
                  s.cancels == made.cancels && s.deletes == made.deletes &&
                  s.replaces == made.replaces && made.executions > 1000 &&
                  made.replaces > 500 && made.cancels > 500,
              "synthetic day: the replay saw every message that was written");
        check(s.all.checked == made.executions && s.all.matched == s.all.checked &&
                  s.regular_hours.matched > 0 &&
                  s.regular_hours.matched < s.all.matched &&
                  replay.divergences().empty() && s.engine_mismatch == 0 &&
                  s.unknown_ref == 0 && s.overfill == 0 && replay.parked() == 0 &&
                  s.parked_crossing == 0,
              "synthetic day: all " + std::to_string(s.all.checked) +
                  " executions match the engine's own fills");
        check(replay.reconcile() == nullptr && book.order_count() == made.resting_at_end,
              "synthetic day: the final book equals the exchange's");

        // The recorded commands drive the other two books to the same events.
        const auto run = [&](auto& other) {
            for (const obfeed::Command& c : log) {
                obfeed::apply(other, c);
            }
            return other.sink().events;
        };
        FastBook fast(rc.base, rc.num_ticks, rc.capacity);
        obbaseline::MapBook<ob::VectorSink> map(rc.base, rc.num_ticks, rc.capacity);
        ob::NaiveBook<ob::VectorSink> naive(rc.base, rc.num_ticks, rc.capacity);
        const std::vector<ob::Event> expected = run(fast);
        check(!expected.empty() && run(map) == expected && run(naive) == expected,
              "synthetic day: the command log gives identical events on all "
              "three books (" +
                  std::to_string(log.size()) + " commands)");
    }
}

}  // namespace obtest
