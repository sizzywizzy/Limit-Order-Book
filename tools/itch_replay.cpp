// Replays one symbol of a NASDAQ TotalView-ITCH 5.0 file through the book,
// checks every execution against it, and times the resulting command stream
// on the fast engine and on the std::map baseline. DECISIONS.md 016.
//
//   itch_replay --symbol=SYM [options] FILE     (FILE "-" reads stdin)
//   itch_replay --list [--top=N] FILE           most active symbols
//
//   --tick=UNITS     ITCH price units per book tick (default 100: one cent)
//   --base=TICKS     lowest price the book holds, in ticks (default 0)
//   --ticks=N        number of price ticks in the book (default 262144)
//   --capacity=N     resting orders the book can hold (default 262144)
//   --no-timing      check only; do not keep or time the command stream
//   --repeat=N       timing passes per book, the quickest is reported (3)
//   --pin=CPU        pin to one logical CPU for the timing passes
//
// The sample files are gzip-compressed and several gigabytes; decompress on
// the fly rather than to disk:   gzip -dc 12302019.NASDAQ_ITCH50.gz |
//                                    itch_replay --symbol=AAPL -
//
// Exit status: 0 if the file was read to the end and the final book agrees
// with the feed; 1 otherwise. Divergences from the exchange are reported,
// not treated as failure: they are the result.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#include "../baseline/book_map.hpp"
#include "../bench/affinity.hpp"
#include "../bench/checksum.hpp"
#include "../bench/timer.hpp"
#include "../feed/itch.hpp"
#include "../feed/itch_replay.hpp"
#include "ob/book_fast.hpp"

namespace {

namespace itch = obfeed::itch;
using itch::Byte;

struct Args {
    std::string file;
    std::string symbol;
    bool list = false;
    std::size_t top = 25;
    std::uint32_t tick = 100;
    long long base = 0;
    std::size_t ticks = std::size_t{1} << 18;
    std::size_t capacity = std::size_t{1} << 18;
    bool timing = true;
    std::size_t repeat = 3;
    bool pin = false;
    std::size_t pin_cpu = 0;
    bool ok = true;
};

Args parse(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        const std::string s = argv[i];
        const auto value = [&s](const char* key) -> const char* {
            const std::size_t n = std::strlen(key);
            return s.compare(0, n, key) == 0 ? s.c_str() + n : nullptr;
        };
        const auto number = [&a](const char* v) {
            char* end = nullptr;
            const unsigned long long n = std::strtoull(v, &end, 10);
            a.ok = a.ok && end != v && *end == '\0';
            return n;
        };
        const char* v = nullptr;
        if ((v = value("--symbol=")) != nullptr) {
            a.symbol = v;
        } else if (s == "--list") {
            a.list = true;
        } else if ((v = value("--top=")) != nullptr) {
            a.top = number(v);
        } else if ((v = value("--tick=")) != nullptr) {
            a.tick = static_cast<std::uint32_t>(number(v));
        } else if ((v = value("--base=")) != nullptr) {
            a.base = static_cast<long long>(number(v));
        } else if ((v = value("--ticks=")) != nullptr) {
            a.ticks = number(v);
        } else if ((v = value("--capacity=")) != nullptr) {
            a.capacity = number(v);
        } else if (s == "--no-timing") {
            a.timing = false;
        } else if ((v = value("--repeat=")) != nullptr) {
            a.repeat = number(v);
        } else if ((v = value("--pin=")) != nullptr) {
            a.pin_cpu = number(v);
            a.pin = true;
        } else if (s == "-" || s.empty() || s[0] != '-') {
            a.file = s;
        } else {
            a.ok = false;
        }
    }
    a.ok = a.ok && !a.file.empty() && (a.list || !a.symbol.empty()) &&
           a.symbol.size() <= 8 && a.tick > 0 && a.ticks > 0 && a.capacity > 0 &&
           a.repeat > 0;
    return a;
}

std::FILE* open_input(const std::string& file) {
    if (file != "-") {
        return std::fopen(file.c_str(), "rb");
    }
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);  // or 0x1A ends the input early
#endif
    return stdin;
}

std::string clock_time(std::uint64_t ns) {
    char buf[32];
    const std::uint64_t s = ns / 1'000'000'000ull;
    std::snprintf(buf, sizeof buf, "%02llu:%02llu:%02llu.%09llu",
                  static_cast<unsigned long long>(s / 3600),
                  static_cast<unsigned long long>(s / 60 % 60),
                  static_cast<unsigned long long>(s % 60),
                  static_cast<unsigned long long>(ns % 1'000'000'000ull));
    return buf;
}

double percent(std::uint64_t part, std::uint64_t whole) {
    return whole == 0 ? 0.0
                      : 100.0 * static_cast<double>(part) / static_cast<double>(whole);
}

unsigned long long ull(std::uint64_t v) { return v; }

bool report_read(const itch::ReadResult& r) {
    std::printf("read %llu messages, %llu bytes\n", ull(r.messages), ull(r.bytes));
    if (r.error != itch::FrameError::None) {
        std::printf("STOPPED at byte %llu: %s\n", ull(r.bytes), itch::name_of(r.error));
        return false;
    }
    return true;
}

// ---- --list ----------------------------------------------------------------

int list_symbols(std::FILE* in, std::size_t top) {
    std::vector<itch::Symbol> names(65536, itch::symbol_from(""));
    std::vector<std::uint64_t> orders(65536, 0);
    std::vector<std::uint64_t> executions(65536, 0);
    const itch::ReadResult r = itch::read_stream(in, [&](const Byte* m, std::size_t) {
        switch (m[0]) {
            case 'R': {
                const itch::StockDirectory d = itch::decode_directory(m);
                names[d.locate] = d.stock;
                break;
            }
            case 'A':
            case 'F':
            case 'X':
            case 'D':
            case 'U': ++orders[itch::locate_of(m)]; break;
            case 'E':
            case 'C':
                ++orders[itch::locate_of(m)];
                ++executions[itch::locate_of(m)];
                break;
            default: break;
        }
    });
    const bool whole = report_read(r);
    std::vector<std::size_t> by(65536);
    for (std::size_t i = 0; i < by.size(); ++i) {
        by[i] = i;
    }
    top = std::min(top, by.size());
    std::partial_sort(
        by.begin(), by.begin() + static_cast<long>(top), by.end(),
        [&](std::size_t x, std::size_t y) { return orders[x] > orders[y]; });
    std::printf("%-8s %8s %14s %12s\n", "symbol", "locate", "order_messages",
                "executions");
    for (std::size_t i = 0; i < top && orders[by[i]] > 0; ++i) {
        std::printf("%.8s %8zu %14llu %12llu\n", names[by[i]].data(), by[i],
                    ull(orders[by[i]]), ull(executions[by[i]]));
    }
    return whole ? 0 : 1;
}

// ---- timing ----------------------------------------------------------------

enum Kind : std::size_t { kAdd, kExecute, kCancel, kReduce, kKinds };
const char* const kKindName[kKinds] = {"add", "execute", "cancel", "reduce"};

Kind kind_of(const obfeed::Command& c) {
    switch (c.kind) {
        case obfeed::Command::Kind::Submit:
            return c.type == ob::OrderType::Limit ? kAdd : kExecute;
        case obfeed::Command::Kind::Cancel: return kCancel;
        case obfeed::Command::Kind::Modify: return kReduce;
    }
    return kAdd;
}

template <typename Book>
std::uint64_t checksum(const Args& a, const std::vector<obfeed::Command>& log) {
    Book book(a.base, a.ticks, a.capacity);
    for (const obfeed::Command& c : log) {
        obfeed::apply(book, c);
    }
    return book.sink().hash;
}

struct Timing {
    std::uint64_t total_ticks{~std::uint64_t{0}};
    std::array<std::array<double, 3>, kKinds> ns{};  // p50, p99, p99.9
    std::array<std::size_t, kKinds> n{};
};

// One timed pass per repeat on a fresh book; keeps the quickest, as the one
// least disturbed by whatever else the machine was doing.
template <typename Book>
Timing time_book(const Args& a, const std::vector<obfeed::Command>& log,
                 double ticks_per_ns) {
    Timing best;
    std::vector<std::uint32_t> lat(log.size());
    for (std::size_t rep = 0; rep < a.repeat; ++rep) {
        Book book(a.base, a.ticks, a.capacity);
        std::uint64_t total = 0;
        for (std::size_t i = 0; i < log.size(); ++i) {
            const obfeed::Command& c = log[i];
            const std::uint64_t t0 = obbench::ticks_begin();
            obfeed::apply(book, c);
            const std::uint64_t t1 = obbench::ticks_end();
            const std::uint64_t d = t1 - t0;
            total += d;
            lat[i] = d > 0xffffffffull ? 0xffffffffu : static_cast<std::uint32_t>(d);
        }
        if (total >= best.total_ticks) {
            continue;
        }
        best.total_ticks = total;
        std::array<std::vector<std::uint32_t>, kKinds> by;
        for (std::size_t i = 0; i < log.size(); ++i) {
            by[kind_of(log[i])].push_back(lat[i]);
        }
        for (std::size_t k = 0; k < kKinds; ++k) {
            std::vector<std::uint32_t>& v = by[k];
            best.n[k] = v.size();
            if (v.empty()) {
                continue;
            }
            std::sort(v.begin(), v.end());
            const double q[3] = {0.50, 0.99, 0.999};
            for (std::size_t j = 0; j < 3; ++j) {
                const auto ix =
                    static_cast<std::size_t>(q[j] * static_cast<double>(v.size() - 1));
                best.ns[k][j] = static_cast<double>(v[ix]) / ticks_per_ns;
            }
        }
    }
    return best;
}

int replay_symbol(std::FILE* in, const Args& a) {
    using FastBook = ob::FastBook<ob::VectorSink>;

    obfeed::ReplayConfig cfg;
    cfg.symbol = itch::symbol_from(a.symbol);
    cfg.units_per_tick = a.tick;
    cfg.base = a.base;
    cfg.num_ticks = a.ticks;
    cfg.capacity = a.capacity;

    FastBook book(cfg.base, cfg.num_ticks, cfg.capacity);
    std::vector<obfeed::Command> log;
    obfeed::ItchReplay<FastBook> replay(book, cfg, a.timing ? &log : nullptr);

    std::uint64_t unknown_types = 0;
    const auto wall0 = std::chrono::steady_clock::now();
    const itch::ReadResult r = itch::read_stream(in, [&](const Byte* m, std::size_t len) {
        unknown_types += itch::message_length(m[0]) == 0;
        replay.on_message(m, len);
    });
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();

    const bool whole = report_read(r);
    std::printf("parse and replay took %.2f s (%.1f million messages/s)\n", seconds,
                seconds > 0 ? static_cast<double>(r.messages) / seconds / 1e6 : 0.0);
    if (unknown_types != 0) {
        std::printf("message types not in the 5.0 specification: %llu (skipped)\n",
                    ull(unknown_types));
    }
    if (!replay.symbol_seen()) {
        std::printf("symbol %s has no stock directory entry in this file\n",
                    a.symbol.c_str());
        return 1;
    }

    const obfeed::ReplayStats& s = replay.stats();
    std::printf("\nsymbol %s, tick = %u price units, band = [%lld, %lld) ticks\n",
                a.symbol.c_str(), a.tick, a.base,
                a.base + static_cast<long long>(a.ticks));
    std::printf(
        "messages: add %llu, executed %llu, executed-with-price %llu, "
        "cancel %llu, delete %llu, replace %llu, hidden trade %llu, "
        "trading action %llu\n",
        ull(s.adds), ull(s.executed), ull(s.executed_with_price), ull(s.cancels),
        ull(s.deletes), ull(s.replaces), ull(s.hidden_trades), ull(s.trading_actions));

    const std::uint64_t entered = s.adds + s.replaces;
    std::printf("\norders entering the book: %llu\n", ull(entered));
    std::printf("  rested on the book        %12llu  %7.3f%%\n", ull(s.rested),
                percent(s.rested, entered));
    std::printf("  parked: would cross       %12llu  %7.3f%%\n", ull(s.parked_crossing),
                percent(s.parked_crossing, entered));
    std::printf("  parked: not a whole tick  %12llu  %7.3f%%\n", ull(s.parked_off_tick),
                percent(s.parked_off_tick, entered));
    std::printf("  parked: outside the band  %12llu  %7.3f%%\n",
                ull(s.parked_out_of_band), percent(s.parked_out_of_band, entered));
    std::printf("  parked: book full         %12llu  %7.3f%%\n", ull(s.parked_book_full),
                percent(s.parked_book_full, entered));
    std::printf("  most orders resting at once: %zu\n", s.max_resting);

    const auto show = [](const char* label, const obfeed::ExecutionCounts& c) {
        std::printf("%s\n", label);
        std::printf("  checked                   %12llu\n", ull(c.checked));
        std::printf("  first in line, same fill  %12llu  %7.3f%%\n", ull(c.matched),
                    percent(c.matched, c.checked));
        std::printf("  not first in line         %12llu  %7.3f%%\n", ull(c.not_front),
                    percent(c.not_front, c.checked));
        std::printf("  not at the best price     %12llu  %7.3f%%\n",
                    ull(c.not_best_price), percent(c.not_best_price, c.checked));
        std::printf("  shares matched            %12llu of %llu\n", ull(c.shares_matched),
                    ull(c.shares));
    };
    show("\nexecutions at the display price (E), whole day:", s.all);
    show("\nexecutions at the display price (E), market hours only:", s.regular_hours);

    if (s.all.not_front != 0) {
        std::printf("\nwhen the \"not first in line\" executions happened:\n");
        for (std::size_t h = 0; h < obfeed::kHalfHours; ++h) {
            if (s.not_front_by_half_hour[h] == 0) {
                continue;
            }
            std::printf("  %02zu:%02zu  checked %8llu  not first %6llu  %7.3f%%\n", h / 2,
                        (h % 2) * 30, ull(s.checked_by_half_hour[h]),
                        ull(s.not_front_by_half_hour[h]),
                        percent(s.not_front_by_half_hour[h], s.checked_by_half_hour[h]));
        }
        const obfeed::NotFrontDetail& d = s.not_front_detail;
        std::printf("of those %llu:\n", ull(s.all.not_front));
        std::printf("  executed order has the lower reference number %8llu\n",
                    ull(d.executed_ref_lower));
        std::printf("    ...the lowest of any order at its price       %8llu\n",
                    ull(d.executed_ref_lowest_at_price));
        std::printf("  executed order came from a replace (U)        %8llu\n",
                    ull(d.executed_from_replace));
        std::printf("    ...a replace that kept its price            %8llu\n",
                    ull(d.executed_from_replace_same_price));
        std::printf("  executed order joined before the open         %8llu\n",
                    ull(d.executed_early));
        std::printf("  order the book had first came from a replace  %8llu\n",
                    ull(d.front_from_replace));
        std::printf("    ...a replace that kept its price            %8llu\n",
                    ull(d.front_from_replace_same_price));
        std::printf("  order the book had first joined before the open %6llu\n",
                    ull(d.front_early));
    }

    std::printf("\nnot checkable against a continuous book:\n");
    std::printf("  executed at another price (C) %10llu  (%llu marked non-printable)\n",
                ull(s.executed_with_price), ull(s.non_printable));
    std::printf("  executions of parked orders   %10llu\n", ull(s.executed_parked));
    std::printf("  hidden-order trades (P)       %10llu\n", ull(s.hidden_trades));
    std::printf(
        "\nfeed problems: unknown reference %llu, duplicate reference %llu, "
        "over-quantity %llu, invalid %llu\n",
        ull(s.unknown_ref), ull(s.duplicate_ref), ull(s.overfill), ull(s.invalid));
    std::printf("engine events other than expected: %llu\n", ull(s.engine_mismatch));

    if (!replay.divergences().empty()) {
        std::printf("\nfirst %zu divergences:\n", replay.divergences().size());
        for (const obfeed::Divergence& d : replay.divergences()) {
            std::printf("  %s ref %llu at %lld ticks: %s",
                        clock_time(d.timestamp).c_str(), ull(d.ref),
                        static_cast<long long>(d.price), obfeed::name_of(d.kind));
            if (d.best) {
                std::printf(" (best %lld", static_cast<long long>(*d.best));
                if (d.front) {
                    std::printf(", first in line %llu", ull(*d.front));
                }
                std::printf(")");
            }
            std::printf("\n");
        }
    }

    const char* wrong = replay.reconcile();
    std::printf("\nfinal book: %zu orders resting, %zu parked; %s\n", book.order_count(),
                replay.parked(),
                wrong == nullptr ? "agrees with the feed order by order" : wrong);

    if (a.timing && !log.empty()) {
        const double ticks_per_ns = obbench::calibrate_ticks_per_ns();
        if (a.pin) {
            if (obbench::pin_to_cpu(a.pin_cpu)) {
                std::printf("\npinned=cpu%zu", a.pin_cpu);
            } else {
                std::printf("\ncannot pin to cpu %zu; running unpinned", a.pin_cpu);
            }
        }
        std::printf(
            "\ncommand stream: %zu calls; timer %s, overhead %.1f ns per call "
            "(included, not subtracted)\n",
            log.size(), obbench::timer_name(),
            static_cast<double>(obbench::timer_overhead_ticks()) / ticks_per_ns);
        using Fast = ob::FastBook<obbench::ChecksumSink>;
        using Map = obbaseline::MapBook<obbench::ChecksumSink>;
        const std::uint64_t hf = checksum<Fast>(a, log);
        const std::uint64_t hm = checksum<Map>(a, log);
        std::printf("event stream checksum: fast %016llx, map %016llx (%s)\n", ull(hf),
                    ull(hm), hf == hm ? "identical" : "DIFFERENT");
        const Timing tf = time_book<ob::FastBook<ob::NullSink>>(a, log, ticks_per_ns);
        const Timing tm =
            time_book<obbaseline::MapBook<ob::NullSink>>(a, log, ticks_per_ns);
        std::printf("%-8s %10s | %8s %8s %8s | %8s %8s %8s | %s\n", "call", "n",
                    "fast p50", "p99", "p99.9", "map p50", "p99", "p99.9",
                    "map/fast p50");
        for (std::size_t k = 0; k < kKinds; ++k) {
            if (tf.n[k] == 0) {
                continue;
            }
            std::printf("%-8s %10zu | %8.0f %8.0f %8.0f | %8.0f %8.0f %8.0f | %.2fx\n",
                        kKindName[k], tf.n[k], tf.ns[k][0], tf.ns[k][1], tf.ns[k][2],
                        tm.ns[k][0], tm.ns[k][1], tm.ns[k][2],
                        tf.ns[k][0] > 0 ? tm.ns[k][0] / tf.ns[k][0] : 0.0);
        }
        const double n = static_cast<double>(log.size());
        std::printf(
            "mean per call: fast %.0f ns, map %.0f ns (nanoseconds, "
            "quickest of %zu passes)\n",
            static_cast<double>(tf.total_ticks) / ticks_per_ns / n,
            static_cast<double>(tm.total_ticks) / ticks_per_ns / n, a.repeat);
        if (hf != hm) {
            return 1;
        }
    }
    return whole && wrong == nullptr && s.engine_mismatch == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    const Args a = parse(argc, argv);
    if (!a.ok) {
        std::fprintf(stderr,
                     "usage: itch_replay --symbol=SYM [--tick=UNITS] [--base=TICKS]\n"
                     "                   [--ticks=N] [--capacity=N] [--no-timing]\n"
                     "                   [--repeat=N] [--pin=CPU] FILE|-\n"
                     "       itch_replay --list [--top=N] FILE|-\n");
        return 2;
    }
    std::FILE* in = open_input(a.file);
    if (in == nullptr) {
        std::fprintf(stderr, "cannot open %s\n", a.file.c_str());
        return 1;
    }
    return a.list ? list_symbols(in, a.top) : replay_symbol(in, a);
}
