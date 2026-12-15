#pragma once

// Tests for the lock-free ring and the three-thread pipeline
// (include/ob/spsc_ring.hpp, tools/pipeline.hpp, DECISIONS.md 017).
//
// These are the tests that mean something under ThreadSanitizer: a wrong
// memory ordering in the ring is a data race long before it is a wrong
// answer on x86.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "../feed/itch_replay.hpp"
#include "../feed/itch_synth.hpp"
#include "../tools/pipeline.hpp"
#include "ob/book_fast.hpp"
#include "ob/spsc_ring.hpp"

namespace obtest {

template <typename CheckFn>
void pipeline_scenarios(CheckFn&& check) {
    {  // one thread: capacity, order, full and empty
        ob::SpscRing<int> ring(5);  // rounds up to 8
        int out = -1;
        bool ok = ring.capacity() == 8 && !ring.try_pop(out) && ring.size() == 0;
        for (int i = 0; i < 8; ++i) {
            ok = ok && ring.try_push(i);
        }
        ok = ok && !ring.try_push(99) && ring.size() == 8;
        for (int i = 0; i < 8; ++i) {
            ok = ok && ring.try_pop(out) && out == i;
        }
        ok = ok && !ring.try_pop(out);
        // Many times round the buffer, never more than three deep.
        int next_in = 0;
        int next_out = 0;
        for (int round = 0; round < 1000; ++round) {
            for (int k = 0; k < 3; ++k) {
                ok = ok && ring.try_push(next_in++);
            }
            for (int k = 0; k < 3; ++k) {
                ok = ok && ring.try_pop(out) && out == next_out++;
            }
        }
        check(ok && ring.size() == 0,
              "ring: first in first out, full at capacity, empty when drained");
        check(ob::SpscRing<int>(0).capacity() == 2 &&
                  ob::SpscRing<int>(1024).capacity() == 1024 &&
                  ob::SpscRing<int>(1025).capacity() == 2048,
              "ring: capacity rounds up to a power of two");
    }
    {  // two threads through a ring small enough to be full and empty often
        constexpr std::uint64_t kCount = 200000;
        ob::SpscRing<std::uint64_t> ring(16);
        std::uint64_t sum = 0;
        std::uint64_t received = 0;
        bool in_order = true;
        std::thread consumer([&] {
            std::uint64_t v = 0;
            while (received < kCount) {
                if (ring.try_pop(v)) {
                    in_order = in_order && v == received;
                    sum += v;
                    ++received;
                } else {
                    std::this_thread::yield();
                }
            }
        });
        for (std::uint64_t i = 0; i < kCount; ++i) {
            while (!ring.try_push(i)) {
                std::this_thread::yield();
            }
        }
        consumer.join();
        check(in_order && received == kCount && sum == kCount * (kCount - 1) / 2 &&
                  ring.size() == 0,
              "ring: 200,000 values cross between two threads in order, none "
              "lost or repeated");
    }
    {  // the wire format the reader stage decodes
        obfeed::Command c;
        c.kind = obfeed::Command::Kind::Modify;
        c.side = ob::Side::Sell;
        c.type = ob::OrderType::FOK;
        c.id = 0xFEDCBA9876543210ull;
        c.price = -12345;
        c.qty = 0x0102030405060708ull;
        obpipe::Byte wire[obpipe::kWireSize];
        obpipe::encode(c, wire);
        obfeed::Command d;
        bool ok = obpipe::decode(wire, d) && d.kind == c.kind && d.side == c.side &&
                  d.type == c.type && d.id == c.id && d.price == c.price &&
                  d.qty == c.qty;
        for (const std::size_t at :
             {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{3}}) {
            obpipe::Byte bad[obpipe::kWireSize];
            obpipe::encode(c, bad);
            bad[at] = 9;
            ok = ok && !obpipe::decode(bad, d);
        }
        check(ok, "pipeline: order-entry messages round-trip and bad ones are refused");
    }
    {  // three threads give the events one thread gives
        obfeed::SynthConfig sc;
        sc.seed = 99;
        sc.operations = 20000;
        std::vector<obfeed::itch::Byte> day;
        static_cast<void>(obfeed::synthesize(sc, day));
        obfeed::ReplayConfig rc;
        rc.symbol = obfeed::itch::symbol_from(sc.symbol);
        rc.num_ticks = sc.num_ticks;
        rc.capacity = sc.capacity;
        ob::FastBook<ob::VectorSink> book(rc.base, rc.num_ticks, rc.capacity);
        std::vector<obfeed::Command> log;
        obfeed::ItchReplay<ob::FastBook<ob::VectorSink>> replay(book, rc, &log);
        static_cast<void>(
            obfeed::itch::scan(day, [&](const obfeed::itch::Byte* m, std::size_t len) {
                replay.on_message(m, len);
            }));
        std::vector<obpipe::Byte> wire = obpipe::encode_all(log);
        wire[5 * obpipe::kWireSize] = 77;  // one message the reader must drop

        const obpipe::Geometry g{rc.base, rc.num_ticks, rc.capacity};
        obpipe::Options opt;
        opt.yield = true;       // CI machines have fewer cores than threads
        opt.ring_capacity = 64; // small: both rings fill and empty repeatedly
        const obpipe::Result one = obpipe::run_single(wire, g, opt);
        const obpipe::Result three = obpipe::run_pipeline(wire, g, opt);
        check(one.commands == log.size() - 1 && one.malformed == 1 &&
                  one.events >= one.commands && one.times.total.size() == one.events,
              "pipeline: one thread handles " + std::to_string(one.commands) +
                  " commands and drops the malformed one");
        check(three.commands == one.commands && three.events == one.events &&
                  three.checksum == one.checksum && three.malformed == 1,
              "pipeline: three threads emit the same event stream as one");
        check(three.times.hop_in.size() == three.commands &&
                  three.times.match.size() == three.commands &&
                  three.times.hop_out.size() == three.events &&
                  three.times.total.size() == three.events,
              "pipeline: every command and event has a recorded timing");
    }
}

}  // namespace obtest
