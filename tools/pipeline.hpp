#pragma once

// Read, match and publish as three threads joined by two rings, and the
// same work done on one thread for comparison. DECISIONS.md 017.
//
//   reader     decodes order-entry messages from bytes and stamps them
//   matcher    owns the book; the only thread that touches it
//   publisher  encodes each event to bytes and folds it into a checksum
//
// The stages do the same work in both arrangements, so the two can be
// compared and must end with the same checksum.

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

#include "../bench/affinity.hpp"
#include "../bench/checksum.hpp"
#include "../bench/timer.hpp"
#include "../feed/itch_replay.hpp"
#include "ob/book_fast.hpp"
#include "ob/spsc_ring.hpp"

namespace obpipe {

using Byte = unsigned char;
using obfeed::Command;

inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}

// ---- inbound wire format ---------------------------------------------------
//
// One order-entry message is 28 bytes, big-endian: kind, side, type, a
// reserved byte, then id, price and quantity as 64-bit integers.

inline constexpr std::size_t kWireSize = 28;

inline void put64(Byte* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<Byte>(v >> (56 - 8 * i));
    }
}
[[nodiscard]] inline std::uint64_t get64(const Byte* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | p[i];
    }
    return v;
}

inline void encode(const Command& c, Byte* out) noexcept {
    out[0] = static_cast<Byte>(c.kind);
    out[1] = static_cast<Byte>(c.side);
    out[2] = static_cast<Byte>(c.type);
    out[3] = 0;
    put64(out + 4, c.id);
    put64(out + 12, static_cast<std::uint64_t>(c.price));
    put64(out + 20, c.qty);
}

// False if the bytes are not a valid message; `out` is then unspecified.
[[nodiscard]] inline bool decode(const Byte* in, Command& out) noexcept {
    if (in[0] > static_cast<Byte>(Command::Kind::Modify) ||
        in[1] > static_cast<Byte>(ob::Side::Sell) ||
        in[2] > static_cast<Byte>(ob::OrderType::FOK) || in[3] != 0) {
        return false;
    }
    out.kind = static_cast<Command::Kind>(in[0]);
    out.side = static_cast<ob::Side>(in[1]);
    out.type = static_cast<ob::OrderType>(in[2]);
    out.id = get64(in + 4);
    out.price = static_cast<ob::Price>(get64(in + 12));
    out.qty = get64(in + 20);
    return true;
}

[[nodiscard]] inline std::vector<Byte> encode_all(std::span<const Command> commands) {
    std::vector<Byte> bytes(commands.size() * kWireSize);
    for (std::size_t i = 0; i < commands.size(); ++i) {
        encode(commands[i], bytes.data() + i * kWireSize);
    }
    return bytes;
}

// ---- outbound --------------------------------------------------------------

// What the publisher does with an event: writes it out as 40 big-endian
// bytes and folds it into the stream checksum. The buffer is reused; there
// is no socket behind it.
class Publisher {
public:
    void publish(const ob::Event& e) noexcept {
        Byte* p = buffer_.data() + at_;
        p[0] = static_cast<Byte>(e.type);
        p[1] = static_cast<Byte>(e.side);
        p[2] = static_cast<Byte>(e.reason);
        p[3] = static_cast<Byte>(e.end);
        p[4] = static_cast<Byte>(e.owner >> 8);
        p[5] = static_cast<Byte>(e.owner);
        p[6] = 0;
        p[7] = 0;
        put64(p + 8, e.id);
        put64(p + 16, e.maker_id);
        put64(p + 24, static_cast<std::uint64_t>(e.price));
        put64(p + 32, e.qty);
        at_ = (at_ + kRecord) % buffer_.size();
        obbench::detail::fold(hash_, e);
        ++events_;
    }
    [[nodiscard]] std::uint64_t checksum() const noexcept { return hash_; }
    [[nodiscard]] std::uint64_t events() const noexcept { return events_; }

private:
    static constexpr std::size_t kRecord = 40;
    std::array<Byte, kRecord * 1024> buffer_{};
    std::size_t at_{0};
    std::uint64_t hash_{obbench::kChecksumSeed};
    std::uint64_t events_{0};
};

// ---- running ---------------------------------------------------------------

struct Geometry {
    ob::Price base{0};
    std::size_t num_ticks{std::size_t{1} << 16};
    std::size_t capacity{std::size_t{1} << 16};
};

struct Options {
    // Messages per second offered to the system. 0 means as fast as the
    // reader can go; then throughput is the result and latency is mostly
    // time spent queued behind a full ring.
    double rate{0};
    double ticks_per_ns{1};
    bool record{true};              // keep per-message timings
    bool yield{false};              // give up the CPU when a ring has nothing
    std::size_t ring_capacity{4096};
    int cpus[3]{-1, -1, -1};        // reader, matcher, publisher; -1 = unpinned
};

// All in timer ticks.
struct Times {
    std::vector<std::uint32_t> total;    // per event: arrival to published
    std::vector<std::uint32_t> hop_in;   // per command: pushed to popped
    std::vector<std::uint32_t> match;    // per command: popped to matched
    std::vector<std::uint32_t> hop_out;  // per event: pushed to popped
};

struct Result {
    std::uint64_t commands{0};
    std::uint64_t events{0};
    std::uint64_t checksum{0};
    std::uint64_t malformed{0};
    double seconds{0};
    std::uint64_t full_in{0};   // times the reader found its ring full
    std::uint64_t full_out{0};  // times the matcher found its ring full
    Times times;
};

namespace detail {

[[nodiscard]] inline std::uint32_t clip(std::uint64_t ticks) noexcept {
    return ticks > 0xffffffffull ? 0xffffffffu : static_cast<std::uint32_t>(ticks);
}

// Arrival time of message `i`. With a rate, it is the time the message was
// due, not the time the reader got to it: a system that falls behind is
// charged for the backlog.
class Arrivals {
public:
    Arrivals(double rate, double ticks_per_ns) noexcept
        : interval_(rate > 0 ? 1e9 / rate * ticks_per_ns : 0), start_(obbench::ticks()) {}

    [[nodiscard]] std::uint64_t wait_for(std::size_t i) const noexcept {
        if (interval_ <= 0) {
            return obbench::ticks();
        }
        const std::uint64_t due =
            start_ + static_cast<std::uint64_t>(interval_ * static_cast<double>(i));
        while (obbench::ticks() < due) {
            cpu_relax();
        }
        return due;
    }

private:
    double interval_;
    std::uint64_t start_;
};

struct Waiter {
    bool yield;
    unsigned spins{0};
    void wait() noexcept {
        if (yield && ++spins > 64) {
            std::this_thread::yield();
        } else {
            cpu_relax();
        }
    }
    void reset() noexcept { spins = 0; }
};

inline void pin(int cpu) noexcept {
    if (cpu >= 0) {
        static_cast<void>(obbench::pin_to_cpu(static_cast<std::size_t>(cpu)));
    }
}

}  // namespace detail

// Everything on the calling thread: decode, match, publish, next message.
[[nodiscard]] inline Result run_single(std::span<const Byte> wire, const Geometry& g,
                                       const Options& opt) {
    struct Sink {
        Publisher* out{nullptr};
        std::vector<std::uint32_t>* total{nullptr};
        std::uint64_t arrived{0};
        void operator()(const ob::Event& e) {
            out->publish(e);
            if (total != nullptr) {
                total->push_back(detail::clip(obbench::ticks() - arrived));
            }
        }
    };
    const std::size_t n = wire.size() / kWireSize;
    Result r;
    Publisher publisher;
    ob::FastBook<Sink> book(g.base, g.num_ticks, g.capacity);
    book.sink().out = &publisher;
    if (opt.record) {
        r.times.total.reserve(n * 3);
        book.sink().total = &r.times.total;
    }
    detail::pin(opt.cpus[1]);

    const auto wall0 = std::chrono::steady_clock::now();
    const detail::Arrivals arrivals(opt.rate, opt.ticks_per_ns);
    for (std::size_t i = 0; i < n; ++i) {
        book.sink().arrived = arrivals.wait_for(i);
        Command c;
        if (!decode(wire.data() + i * kWireSize, c)) {
            ++r.malformed;
            continue;
        }
        obfeed::apply(book, c);
        ++r.commands;
    }
    r.seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    r.events = publisher.events();
    r.checksum = publisher.checksum();
    return r;
}

// Three threads. The calling thread waits for them.
[[nodiscard]] inline Result run_pipeline(std::span<const Byte> wire, const Geometry& g,
                                         const Options& opt) {
    struct In {
        Command command;
        std::uint64_t arrived{0};
        std::uint64_t pushed{0};
        bool stop{false};
    };
    struct Out {
        ob::Event event;
        std::uint64_t arrived{0};
        std::uint64_t pushed{0};
        bool stop{false};
    };
    struct Sink {  // the matcher's: every event goes to the publisher's ring
        ob::SpscRing<Out>* ring{nullptr};
        std::uint64_t arrived{0};
        std::uint64_t full{0};
        bool yield{false};
        void operator()(const ob::Event& e) noexcept {
            Out o;
            o.event = e;
            o.arrived = arrived;
            o.pushed = obbench::ticks();
            detail::Waiter w{yield};
            while (!ring->try_push(o)) {
                ++full;
                w.wait();
            }
        }
    };

    const std::size_t n = wire.size() / kWireSize;
    Result r;
    // Each thread counts and records into its own locals and hands them over
    // as it finishes: three threads updating neighbouring fields of `r`
    // would be sharing cache lines, which is the cost under measurement.
    ob::SpscRing<In> ring_in(opt.ring_capacity);
    ob::SpscRing<Out> ring_out(opt.ring_capacity);
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    const auto arrive_at_start = [&] {
        ready.fetch_add(1, std::memory_order_release);
        while (!go.load(std::memory_order_acquire)) {
            cpu_relax();
        }
    };

    std::thread reader([&] {
        detail::pin(opt.cpus[0]);
        arrive_at_start();
        const detail::Arrivals arrivals(opt.rate, opt.ticks_per_ns);
        detail::Waiter w{opt.yield};
        std::uint64_t full = 0;
        std::uint64_t malformed = 0;
        const auto push = [&](In& m) {
            m.pushed = obbench::ticks();
            w.reset();
            while (!ring_in.try_push(m)) {
                ++full;
                w.wait();
                m.pushed = obbench::ticks();
            }
        };
        for (std::size_t i = 0; i < n; ++i) {
            In m;
            m.arrived = arrivals.wait_for(i);
            if (!decode(wire.data() + i * kWireSize, m.command)) {
                ++malformed;
                continue;
            }
            push(m);
        }
        In last;
        last.stop = true;
        push(last);
        r.full_in = full;
        r.malformed = malformed;
    });

    std::thread matcher([&] {
        detail::pin(opt.cpus[1]);
        ob::FastBook<Sink> book(g.base, g.num_ticks, g.capacity);
        book.sink().ring = &ring_out;
        book.sink().yield = opt.yield;
        std::vector<std::uint32_t> hop_in;
        std::vector<std::uint32_t> match;
        if (opt.record) {
            hop_in.reserve(n);
            match.reserve(n);
        }
        std::uint64_t commands = 0;
        arrive_at_start();
        detail::Waiter w{opt.yield};
        In m;
        for (;;) {
            if (!ring_in.try_pop(m)) {
                w.wait();
                continue;
            }
            w.reset();
            const std::uint64_t popped = obbench::ticks();
            if (m.stop) {
                break;
            }
            book.sink().arrived = m.arrived;
            obfeed::apply(book, m.command);
            ++commands;
            if (opt.record) {
                hop_in.push_back(detail::clip(popped - m.pushed));
                match.push_back(detail::clip(obbench::ticks() - popped));
            }
        }
        r.commands = commands;
        r.full_out = book.sink().full;
        r.times.hop_in = std::move(hop_in);
        r.times.match = std::move(match);
        Out last;
        last.stop = true;
        while (!ring_out.try_push(last)) {
            w.wait();
        }
    });

    std::thread publish([&] {
        detail::pin(opt.cpus[2]);
        Publisher publisher;
        std::vector<std::uint32_t> hop_out;
        std::vector<std::uint32_t> total;
        if (opt.record) {
            hop_out.reserve(n * 3);
            total.reserve(n * 3);
        }
        arrive_at_start();
        detail::Waiter w{opt.yield};
        Out o;
        for (;;) {
            if (!ring_out.try_pop(o)) {
                w.wait();
                continue;
            }
            w.reset();
            const std::uint64_t popped = obbench::ticks();
            if (o.stop) {
                break;
            }
            publisher.publish(o.event);
            if (opt.record) {
                hop_out.push_back(detail::clip(popped - o.pushed));
                total.push_back(detail::clip(obbench::ticks() - o.arrived));
            }
        }
        r.events = publisher.events();
        r.checksum = publisher.checksum();
        r.times.hop_out = std::move(hop_out);
        r.times.total = std::move(total);
    });

    while (ready.load(std::memory_order_acquire) != 3) {
        std::this_thread::yield();
    }
    const auto wall0 = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    reader.join();
    matcher.join();
    publish.join();
    r.seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    return r;
}

}  // namespace obpipe
