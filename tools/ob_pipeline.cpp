// Measures what it costs to split read, match and publish across three
// threads joined by lock-free rings, against doing all three on one thread.
// DECISIONS.md 017; the stages are in pipeline.hpp.
//
//   ob_pipeline [--orders=N] [--seed=S] [--cpus=A,B,C] [--rate=R|auto|0]
//               [--ring=N] [--repeat=N] [--yield]
//   ob_pipeline --itch=FILE --symbol=SYM [...]
//
//   --orders, --seed   size and seed of the generated order flow (1000000, 1)
//   --itch, --symbol   take the order flow from an ITCH file instead
//   --cpus=A,B,C       logical CPUs for reader, matcher and publisher. Use
//                      three different physical cores. Unpinned if omitted.
//   --rate=R           messages per second for the paced runs. "auto" (the
//                      default) is a quarter of the one-thread throughput;
//                      0 skips the paced runs.
//   --ring=N           capacity of each ring (4096)
//   --repeat=N         saturated runs per arrangement, quickest kept (3)
//   --yield            give up the CPU when a ring is empty or full. For
//                      machines with fewer free cores than threads; it adds
//                      scheduler time to every number.
//
// Two questions, two kinds of run. Saturated: the reader goes as fast as it
// can, and the answer is throughput. Paced: messages arrive at a fixed rate
// the system can keep up with, so the rings are nearly always empty and the
// time a message spends crossing one is the hand-off cost itself.
//
// Exit status 0 only if every run emitted the same event stream.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../feed/itch.hpp"
#include "../feed/itch_replay.hpp"
#include "../feed/itch_synth.hpp"
#include "ob/book_fast.hpp"
#include "pipeline.hpp"

namespace {

struct Args {
    std::size_t orders = 1000000;
    std::uint64_t seed = 1;
    std::string itch;
    std::string symbol = "OBSYN";
    int cpus[3] = {-1, -1, -1};
    double rate = -1;  // -1: auto
    std::size_t ring = 4096;
    std::size_t repeat = 3;
    bool yield = false;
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
        const char* v = nullptr;
        if ((v = value("--orders=")) != nullptr) {
            a.orders = std::strtoull(v, nullptr, 10);
        } else if ((v = value("--seed=")) != nullptr) {
            a.seed = std::strtoull(v, nullptr, 10);
        } else if ((v = value("--itch=")) != nullptr) {
            a.itch = v;
        } else if ((v = value("--symbol=")) != nullptr) {
            a.symbol = v;
        } else if ((v = value("--cpus=")) != nullptr) {
            a.ok = a.ok &&
                   std::sscanf(v, "%d,%d,%d", &a.cpus[0], &a.cpus[1], &a.cpus[2]) == 3;
        } else if ((v = value("--rate=")) != nullptr) {
            a.rate = std::strcmp(v, "auto") == 0 ? -1 : std::strtod(v, nullptr);
        } else if ((v = value("--ring=")) != nullptr) {
            a.ring = std::strtoull(v, nullptr, 10);
        } else if ((v = value("--repeat=")) != nullptr) {
            a.repeat = std::strtoull(v, nullptr, 10);
        } else if (s == "--yield") {
            a.yield = true;
        } else {
            a.ok = false;
        }
    }
    a.ok = a.ok && a.orders > 0 && a.ring > 0 && a.repeat > 0 && !a.symbol.empty() &&
           a.symbol.size() <= 8;
    return a;
}

// The order flow: the command stream the ITCH replay produces, either from
// a file or from a generated day.
bool load(const Args& a, std::vector<obfeed::Command>& log, obpipe::Geometry& g) {
    namespace itch = obfeed::itch;
    obfeed::ReplayConfig rc;
    rc.symbol = itch::symbol_from(a.symbol);
    std::vector<itch::Byte> day;
    if (a.itch.empty()) {
        obfeed::SynthConfig sc;
        sc.seed = a.seed;
        sc.operations = a.orders;
        sc.symbol = a.symbol;
        static_cast<void>(obfeed::synthesize(sc, day));
        rc.num_ticks = sc.num_ticks;
        rc.capacity = sc.capacity;
    }
    g = {rc.base, rc.num_ticks, rc.capacity};
    ob::FastBook<ob::VectorSink> book(rc.base, rc.num_ticks, rc.capacity);
    obfeed::ItchReplay<ob::FastBook<ob::VectorSink>> replay(book, rc, &log);
    const auto feed = [&](const itch::Byte* m, std::size_t len) {
        replay.on_message(m, len);
    };
    if (a.itch.empty()) {
        return itch::scan(day, feed).error == itch::FrameError::None;
    }
    std::FILE* in = std::fopen(a.itch.c_str(), "rb");
    if (in == nullptr) {
        std::fprintf(stderr, "cannot open %s\n", a.itch.c_str());
        return false;
    }
    const itch::ReadResult r = itch::read_stream(in, feed);
    std::fclose(in);
    return r.error == itch::FrameError::None && replay.symbol_seen();
}

struct Percentiles {
    double p50{0};
    double p99{0};
    double p999{0};
};

Percentiles percentiles(std::vector<std::uint32_t> v, double ticks_per_ns) {
    Percentiles p;
    if (v.empty()) {
        return p;
    }
    std::sort(v.begin(), v.end());
    const auto at = [&](double q) {
        return static_cast<double>(
                   v[static_cast<std::size_t>(q * static_cast<double>(v.size() - 1))]) /
               ticks_per_ns;
    };
    p = {at(0.50), at(0.99), at(0.999)};
    return p;
}

void row(const char* label, const std::vector<std::uint32_t>& v, double ticks_per_ns) {
    if (v.empty()) {
        std::printf("  %-34s %10s %10s %10s\n", label, "-", "-", "-");
        return;
    }
    const Percentiles p = percentiles(v, ticks_per_ns);
    std::printf("  %-34s %10.0f %10.0f %10.0f\n", label, p.p50, p.p99, p.p999);
}

double rate_of(const obpipe::Result& r) {
    return r.seconds > 0 ? static_cast<double>(r.commands) / r.seconds : 0;
}

}  // namespace

int main(int argc, char** argv) {
    const Args a = parse(argc, argv);
    if (!a.ok) {
        std::fprintf(stderr,
                     "usage: ob_pipeline [--orders=N] [--seed=S] [--cpus=A,B,C]\n"
                     "                   [--rate=R|auto|0] [--ring=N] [--repeat=N]\n"
                     "                   [--yield] [--itch=FILE --symbol=SYM]\n");
        return 2;
    }
    std::vector<obfeed::Command> log;
    obpipe::Geometry g;
    if (!load(a, log, g) || log.empty()) {
        std::fprintf(stderr, "no order flow to run\n");
        return 1;
    }
    const std::vector<obpipe::Byte> wire = obpipe::encode_all(log);

    obpipe::Options opt;
    opt.ticks_per_ns = obbench::calibrate_ticks_per_ns();
    opt.ring_capacity = a.ring;
    opt.yield = a.yield;
    for (int i = 0; i < 3; ++i) {
        opt.cpus[i] = a.cpus[i];
    }
    std::printf("order flow: %zu messages (%s), %zu bytes each on the wire\n", log.size(),
                a.itch.empty() ? "generated" : a.itch.c_str(), obpipe::kWireSize);
    std::printf(
        "hardware threads: %u; cpus reader/matcher/publisher: %d/%d/%d "
        "(-1 = unpinned); ring capacity %zu; waiting: %s\n",
        std::thread::hardware_concurrency(), opt.cpus[0], opt.cpus[1], opt.cpus[2],
        a.ring, a.yield ? "spin then yield" : "busy-spin");
    std::printf("timer: %s, %.3f ticks per ns\n", obbench::timer_name(),
                opt.ticks_per_ns);

    bool same = true;
    std::uint64_t checksum = 0;
    const auto note = [&](const obpipe::Result& r) {
        if (checksum == 0) {
            checksum = r.checksum;
        }
        same = same && r.checksum == checksum && r.malformed == 0 &&
               r.commands == log.size();
    };

    // ---- saturated: throughput ---------------------------------------------
    opt.rate = 0;
    opt.record = false;
    obpipe::Result one;
    obpipe::Result three;
    for (std::size_t i = 0; i < a.repeat; ++i) {
        const obpipe::Result r1 = obpipe::run_single(wire, g, opt);
        note(r1);
        if (i == 0 || r1.seconds < one.seconds) {
            one = r1;
        }
        const obpipe::Result r3 = obpipe::run_pipeline(wire, g, opt);
        note(r3);
        if (i == 0 || r3.seconds < three.seconds) {
            three = r3;
        }
    }
    std::printf("\nsaturated (quickest of %zu):\n", a.repeat);
    std::printf("  one thread     %8.2f million messages/s  (%.0f ns per message)\n",
                rate_of(one) / 1e6, 1e9 / rate_of(one));
    std::printf(
        "  three threads  %8.2f million messages/s  (%.0f ns per message)  "
        "%.2fx\n",
        rate_of(three) / 1e6, 1e9 / rate_of(three), rate_of(three) / rate_of(one));
    std::printf("  ring found full: reader %llu times, matcher %llu times\n",
                static_cast<unsigned long long>(three.full_in),
                static_cast<unsigned long long>(three.full_out));

    // ---- paced: latency ----------------------------------------------------
    const double rate = a.rate < 0 ? rate_of(one) / 4 : a.rate;
    if (rate > 0) {
        opt.rate = rate;
        opt.record = true;
        const obpipe::Result p1 = obpipe::run_single(wire, g, opt);
        note(p1);
        const obpipe::Result p3 = obpipe::run_pipeline(wire, g, opt);
        note(p3);
        std::printf("\npaced at %.0f messages/s (%s), nanoseconds:\n", rate,
                    a.rate < 0 ? "a quarter of the one-thread throughput" : "--rate");
        std::printf("  %-34s %10s %10s %10s\n", "", "p50", "p99", "p99.9");
        row("one thread: arrival to published", p1.times.total, opt.ticks_per_ns);
        row("three threads: arrival to published", p3.times.total, opt.ticks_per_ns);
        row("  reader -> matcher ring", p3.times.hop_in, opt.ticks_per_ns);
        row("  match and emit", p3.times.match, opt.ticks_per_ns);
        row("  matcher -> publisher ring", p3.times.hop_out, opt.ticks_per_ns);
        std::printf("  kept up: one thread %.0f/s, three threads %.0f/s\n", rate_of(p1),
                    rate_of(p3));
    }

    std::printf("\nevent stream checksum %016llx: %s\n",
                static_cast<unsigned long long>(checksum),
                same ? "identical in every run" : "RUNS DIFFER");
    return same ? 0 : 1;
}
