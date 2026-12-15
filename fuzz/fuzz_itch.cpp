// Fuzz target for the ITCH reader and the replay built on it.
//
// The input is treated as an ITCH file. Whatever the bytes are, the reader
// must not read outside them, and the replay must leave the book in a state
// that validates and agrees with its own record of the feed. A sanitizer
// catches the first kind of failure; the checks at the end catch the second.
//
// Build: cmake -DOB_FUZZ=ON (libFuzzer under Clang, a small mutation driver
// otherwise; see fuzz/CMakeLists.txt).

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

#include "../feed/itch.hpp"
#include "../feed/itch_replay.hpp"
#include "../feed/itch_writer.hpp"
#include "ob/book_fast.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    namespace itch = obfeed::itch;
    using Book = ob::FastBook<ob::VectorSink>;

    // A small book, one price unit per tick, so that a fuzzer reaches full
    // books, crossing orders and out-of-band prices quickly.
    obfeed::ReplayConfig cfg;
    cfg.symbol = itch::symbol_from("FUZZ");
    cfg.units_per_tick = 1;
    cfg.base = 0;
    cfg.num_ticks = 1024;
    cfg.capacity = 32;
    Book book(cfg.base, cfg.num_ticks, cfg.capacity);
    obfeed::ItchReplay<Book> replay(book, cfg);

    // The directory entry is given, so the input does not have to guess the
    // symbol before any of its order messages count: they need locate 0x4141.
    std::vector<itch::Byte> preamble;
    itch::Writer(preamble).directory(0x4141, 0, "FUZZ");
    const auto feed = [&](const itch::Byte* m, std::size_t len) {
        // Decode everything decodable, used or not: the point is to run every
        // decoder on every frame the scanner lets through.
        switch (m[0]) {
            case 'S': static_cast<void>(itch::decode_system_event(m)); break;
            case 'R': static_cast<void>(itch::decode_directory(m)); break;
            case 'H': static_cast<void>(itch::decode_trading_action(m)); break;
            case 'A':
            case 'F': static_cast<void>(itch::decode_add(m)); break;
            case 'E': static_cast<void>(itch::decode_executed(m)); break;
            case 'C': static_cast<void>(itch::decode_executed_with_price(m)); break;
            case 'X': static_cast<void>(itch::decode_cancel(m)); break;
            case 'D': static_cast<void>(itch::decode_delete(m)); break;
            case 'U': static_cast<void>(itch::decode_replace(m)); break;
            case 'P': static_cast<void>(itch::decode_trade(m)); break;
            default: break;
        }
        replay.on_message(m, len);
    };
    static_cast<void>(itch::scan(preamble, feed));

    const itch::ScanResult r = itch::scan(std::span<const itch::Byte>(data, size), feed);
    if (r.consumed > size) {
        std::abort();
    }
    if (replay.stats().engine_mismatch != 0 || replay.reconcile() != nullptr) {
        std::abort();
    }
    return 0;
}
