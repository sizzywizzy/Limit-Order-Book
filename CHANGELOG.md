# Changelog

Versions follow [semantic versioning](https://semver.org). While the major number is 0, a
change to the event stream (which events are emitted, or the layout of `ob::Event`) moves
the minor number, because every consumer of the stream is affected.

The version is defined in `include/ob/version.hpp`. A release is a git tag `vX.Y.Z` on a
commit where that header says the same thing; the release workflow refuses a tag that
does not match.

## 0.2.0 (not yet tagged)

Changed, and breaking for anything that reads the event stream:

- Every order entry now ends with exactly one of `Accepted`, `Done` or `Rejected`. A
  market, IOC or fully filled limit order used to end with nothing after its trades; it now
  ends with `Done`, which carries the unfilled quantity and the reason (DECISIONS 012).
- `ob::Event` gained `end` (why an order left) and `owner`. They use bytes that were
  padding, so the event is still 40 bytes.
- `Cancelled` carries a reason: requested, or self-trade prevention.

Added:

- Self-trade prevention with two policies, cancel newest and cancel oldest (013).
- Trading state, `Open` or `Halted`, with a `StateChanged` event (014).
- `FastBook::replay` and `ob::rebuild`: a book rebuilt from its own event log (015).
- `front_order(side)` on all three books.
- `baseline/book_map.hpp`: a conventional `std::map` order book, held to the same tests as
  the engine, as the baseline that speedups are quoted against (011).
- `feed/`: a NASDAQ TotalView-ITCH 5.0 reader and a replay that checks each execution in
  the feed against the book (016), with `tools/itch_replay` and `tools/itch_synth`. Run
  on NASDAQ's sample day of 30 December 2019: 98.89% of 215,650 displayed executions were
  of the order the book had first in line.
- `include/ob/spsc_ring.hpp` and `tools/ob_pipeline`: read, match and publish on three
  threads joined by lock-free rings, with the hand-off cost measured (017).
- Fuzz targets for the ITCH reader and for the three books against each other (`fuzz/`).
- CI jobs for ThreadSanitizer, fuzzing, coverage and formatting; `.clang-format` and
  `scripts/format.sh`; a release workflow that builds and tests a tag before publishing it.
- `scripts/bare_metal.sh`, the measurement run for an isolated Linux machine. It has not
  been run on one yet.

Changed in the benchmark:

- The timer is serialised (`lfence; rdtsc ... rdtscp; lfence`) and its overhead is printed.
- `--pin=CPU`, a per-seed event-stream checksum, and a runner that refuses to report a
  speedup if the books disagree (`scripts/run_bench.sh`).
- Speedups are reported against the `std::map` book, per seed, with the spread.

## 0.1.0 (commit 050d21b, 2026-08-28)

The matching engine and its tests: `FastBook` (flat price levels, a tiered bitmap for the
best price, intrusive FIFO queues, a slot pool, an open-addressing id index), `NaiveBook`
as the correctness oracle, limit, market, IOC and FOK orders, cancel and modify, the event
stream, unit, property and differential tests, the latency benchmark and the dashboard.
