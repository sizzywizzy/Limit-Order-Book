#pragma once

// NASDAQ TotalView-ITCH 5.0 as it is distributed in the daily sample files:
// a sequence of messages, each preceded by a two-byte big-endian length.
//
// Field offsets and message lengths are from the Nasdaq TotalView-ITCH 5.0
// specification. Every message type in it is known here by length; only the
// ones that change a displayed book, or that the replay needs for context,
// are decoded into structs. See DECISIONS.md 016.
//
// Not engine code: this directory may use the standard library freely.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace obfeed::itch {

using Byte = unsigned char;

// All integers on the wire are unsigned and big-endian.
[[nodiscard]] constexpr std::uint16_t be16(const Byte* p) noexcept {
    return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}
[[nodiscard]] constexpr std::uint32_t be32(const Byte* p) noexcept {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
           (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
}
[[nodiscard]] constexpr std::uint64_t be48(const Byte* p) noexcept {
    return (std::uint64_t{be16(p)} << 32) | be32(p + 2);
}
[[nodiscard]] constexpr std::uint64_t be64(const Byte* p) noexcept {
    return (std::uint64_t{be32(p)} << 32) | be32(p + 4);
}

// Length in bytes of a message of this type, type byte included. 0 if the
// type is not in the 5.0 specification.
[[nodiscard]] constexpr std::size_t message_length(Byte type) noexcept {
    switch (type) {
        case 'S': return 12;  // system event
        case 'R': return 39;  // stock directory
        case 'H': return 25;  // stock trading action
        case 'Y': return 20;  // Reg SHO restriction
        case 'L': return 26;  // market participant position
        case 'V': return 35;  // MWCB decline level
        case 'W': return 12;  // MWCB status
        case 'K': return 28;  // IPO quoting period update
        case 'J': return 35;  // LULD auction collar
        case 'h': return 21;  // operational halt
        case 'A': return 36;  // add order
        case 'F': return 40;  // add order with MPID attribution
        case 'E': return 31;  // order executed
        case 'C': return 36;  // order executed with price
        case 'X': return 23;  // order cancel (partial)
        case 'D': return 19;  // order delete
        case 'U': return 35;  // order replace
        case 'P': return 44;  // trade (non-displayed order, not on the book)
        case 'Q': return 40;  // cross trade
        case 'B': return 19;  // broken trade
        case 'I': return 50;  // net order imbalance indicator
        case 'N': return 20;  // retail price improvement indicator
        case 'O': return 48;  // direct listing with capital raise
        default: return 0;
    }
}

// Every message starts the same way: type (1), stock locate (2), tracking
// number (2), timestamp in nanoseconds since midnight (6).
inline constexpr std::size_t kHeaderSize = 11;
[[nodiscard]] constexpr std::uint16_t locate_of(const Byte* m) noexcept {
    return be16(m + 1);
}
[[nodiscard]] constexpr std::uint64_t timestamp_of(const Byte* m) noexcept {
    return be48(m + 5);
}

using Symbol = std::array<char, 8>;  // left justified, space padded

[[nodiscard]] constexpr Symbol symbol_from(std::string_view s) noexcept {
    Symbol out{' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
    for (std::size_t i = 0; i < s.size() && i < out.size(); ++i) {
        out[i] = s[i];
    }
    return out;
}
[[nodiscard]] constexpr Symbol symbol_at(const Byte* p) noexcept {
    Symbol out{};
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(p[i]);
    }
    return out;
}

// ---- decoded messages ------------------------------------------------------
//
// Each decode_* reads a fixed number of bytes: message_length() of its type.
// scan() below only hands out messages whose frame length equals that, so a
// decoder called from a scan callback never reads outside the frame.
//
// Prices are Price(4): an integer with four implied decimal places, so
// 1234500 is $123.45.

struct SystemEvent {  // 'S'
    std::uint64_t timestamp;
    char code;  // O start of messages, S system hours, Q market hours open,
                // M market hours close, E end of system hours, C end
};
struct StockDirectory {  // 'R'
    std::uint16_t locate;
    Symbol stock;
};
struct TradingAction {  // 'H'
    std::uint16_t locate;
    std::uint64_t timestamp;
    Symbol stock;
    char state;  // H halted, P paused, Q quotation only, T trading
};
struct AddOrder {  // 'A' and 'F'
    std::uint16_t locate;
    std::uint64_t timestamp;
    std::uint64_t ref;
    bool buy;
    std::uint32_t shares;
    Symbol stock;
    std::uint32_t price;
};
struct OrderExecuted {  // 'E': at the order's display price
    std::uint16_t locate;
    std::uint64_t timestamp;
    std::uint64_t ref;
    std::uint32_t shares;
    std::uint64_t match;
};
struct OrderExecutedWithPrice {  // 'C': at some other price
    std::uint16_t locate;
    std::uint64_t timestamp;
    std::uint64_t ref;
    std::uint32_t shares;
    std::uint64_t match;
    bool printable;
    std::uint32_t price;
};
struct OrderCancel {  // 'X': part of the order is removed
    std::uint16_t locate;
    std::uint64_t timestamp;
    std::uint64_t ref;
    std::uint32_t shares;
};
struct OrderDelete {  // 'D'
    std::uint16_t locate;
    std::uint64_t timestamp;
    std::uint64_t ref;
};
struct OrderReplace {  // 'U': the old reference dies, a new one takes over
    std::uint16_t locate;
    std::uint64_t timestamp;
    std::uint64_t original_ref;
    std::uint64_t new_ref;
    std::uint32_t shares;
    std::uint32_t price;
};
struct Trade {  // 'P': a non-displayed order traded; the book is unaffected
    std::uint16_t locate;
    std::uint64_t timestamp;
    std::uint32_t shares;
    std::uint32_t price;
};

[[nodiscard]] constexpr SystemEvent decode_system_event(const Byte* m) noexcept {
    return {timestamp_of(m), static_cast<char>(m[11])};
}
[[nodiscard]] constexpr StockDirectory decode_directory(const Byte* m) noexcept {
    return {locate_of(m), symbol_at(m + 11)};
}
[[nodiscard]] constexpr TradingAction decode_trading_action(const Byte* m) noexcept {
    return {locate_of(m), timestamp_of(m), symbol_at(m + 11), static_cast<char>(m[19])};
}
[[nodiscard]] constexpr AddOrder decode_add(const Byte* m) noexcept {
    return {locate_of(m), timestamp_of(m),   be64(m + 11), m[19] == 'B',
            be32(m + 20), symbol_at(m + 24), be32(m + 32)};
}
[[nodiscard]] constexpr OrderExecuted decode_executed(const Byte* m) noexcept {
    return {locate_of(m), timestamp_of(m), be64(m + 11), be32(m + 19), be64(m + 23)};
}
[[nodiscard]] constexpr OrderExecutedWithPrice decode_executed_with_price(
    const Byte* m) noexcept {
    return {locate_of(m), timestamp_of(m), be64(m + 11), be32(m + 19),
            be64(m + 23), m[31] == 'Y',    be32(m + 32)};
}
[[nodiscard]] constexpr OrderCancel decode_cancel(const Byte* m) noexcept {
    return {locate_of(m), timestamp_of(m), be64(m + 11), be32(m + 19)};
}
[[nodiscard]] constexpr OrderDelete decode_delete(const Byte* m) noexcept {
    return {locate_of(m), timestamp_of(m), be64(m + 11)};
}
[[nodiscard]] constexpr OrderReplace decode_replace(const Byte* m) noexcept {
    return {locate_of(m), timestamp_of(m), be64(m + 11),
            be64(m + 19), be32(m + 27),    be32(m + 31)};
}
[[nodiscard]] constexpr Trade decode_trade(const Byte* m) noexcept {
    return {locate_of(m), timestamp_of(m), be32(m + 20), be32(m + 32)};
}

// ---- framing ---------------------------------------------------------------

enum class FrameError : std::uint8_t {
    None,
    EmptyFrame,      // a length prefix of zero
    LengthMismatch,  // a known type whose frame is not the specified length
    Truncated,       // the input ended inside a frame
};

[[nodiscard]] constexpr const char* name_of(FrameError e) noexcept {
    switch (e) {
        case FrameError::None: return "none";
        case FrameError::EmptyFrame: return "empty frame";
        case FrameError::LengthMismatch: return "length does not match type";
        case FrameError::Truncated: return "input ends inside a frame";
    }
    return "?";
}

struct ScanResult {
    std::size_t consumed{0};  // bytes of whole frames handed to the callback
    std::uint64_t messages{0};
    FrameError error{FrameError::None};
};

// Splits `buf` into frames and calls fn(message, length) for each whole one.
// Stops without error at a frame that is not all there yet; `consumed` says
// where it starts. A type the specification does not list is passed through
// (the length prefix still says where the next frame is), so a later
// revision's new message does not break the reader; the callback decides
// what to do with it. A known type with the wrong length is an error and
// nothing after it is delivered: the frame boundaries can no longer be
// trusted.
template <typename Fn>
[[nodiscard]] ScanResult scan(std::span<const Byte> buf, Fn&& fn) {
    ScanResult r;
    while (buf.size() - r.consumed >= 2) {
        const Byte* frame = buf.data() + r.consumed;
        const std::size_t len = be16(frame);
        if (len == 0) {
            r.error = FrameError::EmptyFrame;
            return r;
        }
        if (buf.size() - r.consumed - 2 < len) {
            break;
        }
        const Byte* message = frame + 2;
        const std::size_t expected = message_length(message[0]);
        if (expected != 0 && expected != len) {
            r.error = FrameError::LengthMismatch;
            return r;
        }
        fn(message, len);
        r.consumed += 2 + len;
        ++r.messages;
    }
    return r;
}

struct ReadResult {
    std::uint64_t bytes{0};  // offset of the first byte not consumed
    std::uint64_t messages{0};
    FrameError error{FrameError::None};
};

// Streams `in` through scan() in chunks, carrying a partial frame over to
// the next read. Works on a pipe, so `gzip -dc day.gz | itch_replay ... -`
// never needs the decompressed file on disk.
template <typename Fn>
[[nodiscard]] ReadResult read_stream(std::FILE* in, Fn&& fn,
                                     std::size_t chunk = std::size_t{1} << 20) {
    // Room for one read plus the largest possible frame left over before it.
    std::vector<Byte> buf(chunk + 2 + 65535);
    std::size_t have = 0;
    ReadResult out;
    for (;;) {
        const std::size_t got = std::fread(buf.data() + have, 1, buf.size() - have, in);
        have += got;
        const ScanResult r = scan(std::span<const Byte>(buf.data(), have), fn);
        out.messages += r.messages;
        out.bytes += r.consumed;
        if (r.error != FrameError::None) {
            out.error = r.error;
            return out;
        }
        have -= r.consumed;
        std::memmove(buf.data(), buf.data() + r.consumed, have);
        if (got == 0) {
            break;
        }
    }
    if (have != 0) {
        out.error = FrameError::Truncated;
    }
    return out;
}

}  // namespace obfeed::itch
