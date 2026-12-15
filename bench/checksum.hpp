#pragma once

// FNV-1a over an event stream. Two runs that print the same checksum emitted
// the same events in the same order; it is how the benchmark runner, the
// ITCH replay and the pipeline check that different books, or the same book
// on different threads, did the same thing.

#include <cstdint>

#include "ob/events.hpp"

namespace obbench {

inline constexpr std::uint64_t kChecksumSeed = 0xcbf29ce484222325ull;

namespace detail {
inline void fold(std::uint64_t& h, std::uint64_t v) noexcept {
    for (int byte = 0; byte < 8; ++byte) {
        h = (h ^ ((v >> (8 * byte)) & 0xffu)) * 0x100000001b3ull;
    }
}
inline void fold(std::uint64_t& h, const ob::Event& e) noexcept {
    fold(h, (static_cast<std::uint64_t>(e.owner) << 32) |
                (static_cast<std::uint64_t>(e.end) << 24) |
                (static_cast<std::uint64_t>(e.type) << 16) |
                (static_cast<std::uint64_t>(e.side) << 8) |
                static_cast<std::uint64_t>(e.reason));
    fold(h, e.id);
    fold(h, e.maker_id);
    fold(h, static_cast<std::uint64_t>(e.price));
    fold(h, e.qty);
}
}  // namespace detail

// A sink that keeps only the checksum and a count.
struct ChecksumSink {
    std::uint64_t hash{kChecksumSeed};
    std::uint64_t events{0};
    void operator()(const ob::Event& e) noexcept {
        detail::fold(hash, e);
        ++events;
    }
};

}  // namespace obbench
