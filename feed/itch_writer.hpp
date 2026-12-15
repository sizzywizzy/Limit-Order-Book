#pragma once

// Encoders for the ITCH messages the replay reads. Used to build streams for
// the tests, the fuzzer's seed inputs and tools/itch_synth; nothing here is
// needed to read a real file.

#include <cstdint>
#include <string_view>
#include <vector>

#include "itch.hpp"

namespace obfeed::itch {

class Writer {
public:
    explicit Writer(std::vector<Byte>& out) noexcept : out_(out) {}

    void system_event(std::uint64_t ts, char code) {
        begin('S', 0, ts);
        put8(static_cast<Byte>(code));
    }
    void directory(std::uint16_t locate, std::uint64_t ts, std::string_view stock) {
        begin('R', locate, ts);
        put_symbol(stock);
        pad(' ', 39 - 19);  // the classification fields, none of them read
    }
    void trading_action(std::uint16_t locate, std::uint64_t ts, std::string_view stock,
                        char state) {
        begin('H', locate, ts);
        put_symbol(stock);
        put8(static_cast<Byte>(state));
        pad(' ', 5);  // reserved (1) and reason (4)
    }
    void add(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref, bool buy,
             std::uint32_t shares, std::string_view stock, std::uint32_t price) {
        begin('A', locate, ts);
        add_body(ref, buy, shares, stock, price);
    }
    void add_attributed(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref,
                        bool buy, std::uint32_t shares, std::string_view stock,
                        std::uint32_t price, std::string_view mpid) {
        begin('F', locate, ts);
        add_body(ref, buy, shares, stock, price);
        for (std::size_t i = 0; i < 4; ++i) {
            put8(static_cast<Byte>(i < mpid.size() ? mpid[i] : ' '));
        }
    }
    void executed(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref,
                  std::uint32_t shares, std::uint64_t match) {
        begin('E', locate, ts);
        put64(ref);
        put32(shares);
        put64(match);
    }
    void executed_with_price(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref,
                             std::uint32_t shares, std::uint64_t match, bool printable,
                             std::uint32_t price) {
        begin('C', locate, ts);
        put64(ref);
        put32(shares);
        put64(match);
        put8(printable ? 'Y' : 'N');
        put32(price);
    }
    void cancel(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref,
                std::uint32_t shares) {
        begin('X', locate, ts);
        put64(ref);
        put32(shares);
    }
    void del(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref) {
        begin('D', locate, ts);
        put64(ref);
    }
    void replace(std::uint16_t locate, std::uint64_t ts, std::uint64_t original_ref,
                 std::uint64_t new_ref, std::uint32_t shares, std::uint32_t price) {
        begin('U', locate, ts);
        put64(original_ref);
        put64(new_ref);
        put32(shares);
        put32(price);
    }
    void trade(std::uint16_t locate, std::uint64_t ts, bool buy, std::uint32_t shares,
               std::string_view stock, std::uint32_t price, std::uint64_t match) {
        begin('P', locate, ts);
        put64(0);  // order reference: always zero for a non-displayed order
        put8(buy ? 'B' : 'S');
        put32(shares);
        put_symbol(stock);
        put32(price);
        put64(match);
    }
    // Any other frame, for tests of how the reader treats it.
    void raw(std::span<const Byte> message) {
        put16(static_cast<std::uint16_t>(message.size()));
        out_.insert(out_.end(), message.begin(), message.end());
    }

private:
    void begin(char type, std::uint16_t locate, std::uint64_t ts) {
        put16(static_cast<std::uint16_t>(message_length(static_cast<Byte>(type))));
        put8(static_cast<Byte>(type));
        put16(locate);
        put16(0);  // tracking number
        put16(static_cast<std::uint16_t>(ts >> 32));
        put32(static_cast<std::uint32_t>(ts));
    }
    void add_body(std::uint64_t ref, bool buy, std::uint32_t shares,
                  std::string_view stock, std::uint32_t price) {
        put64(ref);
        put8(buy ? 'B' : 'S');
        put32(shares);
        put_symbol(stock);
        put32(price);
    }
    void put8(Byte b) { out_.push_back(b); }
    void put16(std::uint16_t v) {
        put8(static_cast<Byte>(v >> 8));
        put8(static_cast<Byte>(v));
    }
    void put32(std::uint32_t v) {
        put16(static_cast<std::uint16_t>(v >> 16));
        put16(static_cast<std::uint16_t>(v));
    }
    void put64(std::uint64_t v) {
        put32(static_cast<std::uint32_t>(v >> 32));
        put32(static_cast<std::uint32_t>(v));
    }
    void put_symbol(std::string_view s) {
        for (const char c : symbol_from(s)) {
            put8(static_cast<Byte>(c));
        }
    }
    void pad(char c, std::size_t n) { out_.insert(out_.end(), n, static_cast<Byte>(c)); }

    std::vector<Byte>& out_;
};

}  // namespace obfeed::itch
