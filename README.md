# Limit Order Book & Matching Engine

[![build and test](https://github.com/sizzywizzy/Limit-Order-Book/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/sizzywizzy/Limit-Order-Book/actions/workflows/ci.yml?query=branch%3Amain)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus&logoColor=white)](https://en.cppreference.com/w/cpp/23)
[![License: MIT](https://img.shields.io/badge/license-MIT-green.svg)](LICENSE)

A price-time priority matching engine for one European option series, in C++23, with a
NASDAQ ITCH replay that checks its matching against a real exchange day and a three-thread
pipeline around it.

The engine, `FastBook`, keeps price levels in a flat array indexed by tick, finds the best
price with a three-tier bitmap, queues orders at a level in an intrusive list of pool slots,
and looks orders up by id in an open-addressing table. It contains no `std::map`,
`std::unordered_map` or heap, and it does not allocate after construction.

Two other books implement the same interface and emit the same events:

- **`NaiveBook`**, the correctness oracle: sorted vectors, linked lists, and a linear scan for
  every id lookup. It is slow and easy to check by reading. The engine is tested against it.
- **`MapBook`**, the performance baseline: the conventional `std::map` + `std::list` +
  `std::unordered_map` book. Every speedup below is against this one.

| | |
|---|---|
| **Engine** | Limit, market, IOC and FOK orders · cancel · modify (in-place reduce, otherwise cancel-replace) · self-trade prevention · halted and open states · a terminal event for every order · rebuild from the event log · level-2 snapshots |
| **Around it** | ITCH 5.0 reader and replay ([below](#real-data-itch-replay)) · read, match and publish on three threads joined by lock-free rings ([below](#three-threads)) · latency benchmark with depth and capacity sweeps |
| **Checked by** | Unit, property and differential tests on all three books · ASan, UBSan and ThreadSanitizer · two fuzz targets · coverage and format checks in CI |
| **Not done** | A run on bare-metal Linux with hardware counters · auctions · more than one instrument |
| **Last measured** | December 2026, on a laptop — see [RESULTS.md](RESULTS.md) for the conditions |

## Results

`FastBook` against `MapBook` on the same operation stream: 5 seeds × 2,000,000
operations, about 200 resting orders, nanoseconds per operation. Speedup is the
baseline divided by the engine, taken per seed; the figure shown is the median seed.

| Operation | Share of flow | map p50 | fast p50 | Speedup | map p99 | fast p99 | Speedup |
|---|---|---|---|---|---|---|---|
| Cancel | 45% | 226 | 114 | **1.97×** | 526 | 308 | **1.67×** |
| Add, rests | 48% | 376 | 235 | **1.60×** | 832 | 420 | **1.94×** |
| Add, trades | 5% | 123 | 241 | **0.53×** | 1,270 | 485 | **2.57×** |
| Reduce in place | 2% | 98 | 92 | **1.05×** | 149 | 159 | **0.70×** |

`FastBook` is about twice as fast as the `std::map` book on cancel, which is the operation
it is designed around, and 1.6× on orders that rest. It is **slower at the median on orders
that trade on arrival** (0.53×) while being 2.6× faster on the same operation at p99, and
in-place reduce is level at the median and slower in the tail. The slow median is the id
index: each new id probes a random slot of a 2 MiB table, where the baseline's hash table
gets consecutive buckets for consecutive ids. The capacity sweep in RESULTS.md shows that
directly.

What is under the baseline matters as much as the engine does. Under Linux (WSL2, glibc)
the same four rows read 1.72×, 1.13×, 0.55× and 0.97× at the median. On the real AAPL
order stream from the replay below, the engine averages 205 ns a call against 383 ns on
Windows and 244 ns against 326 ns under Linux; on a generated stream with the same
settings the `std::map` book is the faster of the two under Linux (196 ns against 239 ns).

Against book size, both books cancel in roughly constant time and the oracle's scan does not:

![cancel latency vs book size](docs/figures/latency_vs_depth.png)

Method, the full percentile tables, the sweeps and the caveats are in [RESULTS.md](RESULTS.md).
These are numbers from a laptop, not from a tuned server.

## Real data: ITCH replay

`tools/itch_replay` reads a NASDAQ TotalView-ITCH 5.0 file and replays one symbol through
the book. ITCH is the exchange's output: it says which resting order was executed, not what
the incoming order was. So for each execution the replay asks the book whether that order
is first in line at the best price. If it is, it sends the matching order through the
engine and requires the same fill; if it is not, it counts a divergence and applies the
exchange's outcome. At the end the book must hold exactly the orders the feed says are open.

```bash
gzip -dc 12302019.NASDAQ_ITCH50.gz | ./build/tools/itch_replay --symbol=AAPL -
gzip -dc 12302019.NASDAQ_ITCH50.gz | ./build/tools/itch_replay --list -   # busiest symbols
```

The file is NASDAQ's, from the sample directory at `emi.nasdaq.com/ITCH/Nasdaq ITCH/`; it
is 3.5 GB and is not in this repository.

Run on NASDAQ's public sample day for **30 December 2019** (268,744,780 messages), six of
the most active symbols:

| Symbol | Orders | Executions checked | First in line, same fill | At the best price, not first | Away from the best price |
|---|---|---|---|---|---|
| AAPL | 795,712 | 60,203 | 59,552 (98.92%) | 651 | 0 |
| MSFT | 630,899 | 34,739 | 33,664 (96.91%) | 1,075 | 0 |
| AMD | 733,505 | 36,922 | 36,511 (98.89%) | 411 | 0 |
| MU | 421,981 | 21,513 | 21,404 (99.49%) | 109 | 0 |
| QQQ | 1,221,096 | 21,075 | 20,921 (99.27%) | 154 | 0 |
| SPY | 1,109,146 | 41,198 | 41,198 (100.00%) | 0 | 0 |
| **All six** | 4,912,339 | 215,650 | **213,250 (98.89%)** | 2,400 | 0 |

**The exchange executed the order this engine had first in line 98.9% of the time,
and never executed an order away from the best price.** Every message applied cleanly and
the book ends the day as the feed says.

The 2,400 exceptions are not random. 85% fall in the half
hour after the open, none involves a replace, and **in every one of them the executed
order has the lowest reference number of any order at its price**: it was the order the
exchange had received first, and the feed showed it joining the book later. Ranked by time
of receipt it was first in line. That points at orders held for the regular session being
ranked by their entry time when they are released at the open, which a replay in feed
order cannot see. RESULTS.md has the breakdown and separates what is measured from what is
inferred.

## Three threads

`tools/ob_pipeline` runs a reader, the matcher and a publisher on three threads joined by
two single-producer single-consumer rings (`include/ob/spsc_ring.hpp`), and compares that
with the same work on one thread. The book itself stays single-threaded.

| | One thread | Three threads |
|---|---|---|
| Throughput, saturated | 3.23 M messages/s | 1.62 M messages/s (0.50×) |
| Arrival to published, p50, at 807,000 messages/s | 0.41 µs | 1.89 µs |
| of which the two ring hops, p50 | — | 0.44 µs + 0.69 µs |

Three threads are slower here. A message is about 310 ns of work on one thread, which is
less than a single hand-off costs on this machine, so the pipeline spends more on moving
messages between cores than it saves. Both arrangements emit the same events, checked on
every run. RESULTS.md has the full output and what it does and does not show.

## Build and test

Needs CMake 3.16+ and a C++23 compiler (g++ 13+ or clang 17+). Catch2 v3 is fetched at
configure time unless it is already installed.

```bash
git clone https://github.com/sizzywizzy/Limit-Order-Book.git && cd Limit-Order-Book
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/ob_demo        # a few orders into one series: events and depth on stdout
./build/tools/itch_synth --out=day.itch && ./build/tools/itch_replay --symbol=OBSYN day.itch
./build/tools/ob_pipeline --cpus=2,4,6           # three different physical cores
```

Without CMake or Catch2, one file runs the same checks:

```bash
g++ -std=c++23 -O2 -I include tests/standalone_runner.cpp -o ob_check
./ob_check                      # CI-sized
./ob_check 10000 300 1000000    # full size, about a minute
```

| CMake option | Default | Purpose |
|---|---|---|
| `OB_BUILD_TESTS` | `ON` | Build the test executables |
| `OB_BUILD_BENCH` | `ON` | Build `ob_bench` |
| `OB_BUILD_TOOLS` | `ON` | Build `itch_replay`, `itch_synth` and `ob_pipeline` |
| `OB_WERROR` | `OFF` | Warnings as errors (CI sets it) |
| `OB_NATIVE` | `OFF` | `-march=native`; use it for benchmark builds |
| `OB_SANITIZE` | `OFF` | ASan + UBSan |
| `OB_TSAN` | `OFF` | ThreadSanitizer, for the ring and the pipeline |
| `OB_COVERAGE` | `OFF` | Coverage instrumentation |
| `OB_FUZZ` | `OFF` | Fuzz targets: libFuzzer under Clang, a mutation driver otherwise |

### Tests

| Layer | Executable | Checks |
|---|---|---|
| Unit | `ob_test_basic` | Value types, the bitmap and id index; every order type, modify case, reject reason, self-trade policy and halt rule on all three books; rebuild from a log |
| Property | `ob_test_properties` | Invariants after every operation of seeded random sequences on all three books, including one terminal event per order; rebuild from the log, then identical behaviour; replay determinism; zero allocations in `FastBook` after warm-up |
| Differential | `ob_test_differential` | `FastBook` against `NaiveBook` and against `MapBook`: event streams compared after every operation, book state at checkpoints, under both self-trade policies |
| Feed | `ob_test_feed` | ITCH framing and every decoded field; the replay's handling of each message type and each kind of divergence; a generated day through all three books |
| Pipeline | `ob_test_pipeline` | The ring on one thread and across two; three threads emit the same events as one |
| All of it, no framework | `ob_test_standalone` | The same scenarios and harness, built from one file |

At full size that is 10,000 random sequences per book and 1,000,000 differential operations
per pair. CI builds with gcc and clang, and runs the suite again under ASan + UBSan, the
pipeline tests under ThreadSanitizer, each fuzz target for a minute under libFuzzer, a
coverage report, and a format check. What was run for the numbers in this repository, and
what was not, is in [RESULTS.md](RESULTS.md#correctness).

## Benchmark

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOB_NATIVE=ON && cmake --build build -j
bash scripts/run_bench.sh ./build/bench/ob_bench data      # 5 seeds x 3 books
python3 scripts/plot.py data/*_s*.csv --outdir docs/figures
python3 scripts/sweep_depth.py --bench ./build/bench/ob_bench
python3 scripts/sweep_capacity.py --bench ./build/bench/ob_bench
```

`ob_bench` writes one CSV row per timed operation. It also prints a checksum of the events
it produced; `run_bench.sh` stops if the books disagree on it for any seed, so a speedup is
always between two runs that did the same work.

`python3 scripts/build_dashboard.py` then writes `docs/dashboard.html`, a single page with the
same numbers and a replay of a recorded run.

## Layout

```
include/ob/            the engine: FastBook, its structures, NaiveBook, the SPSC ring, types
baseline/book_map.hpp  MapBook, the std::map baseline (not part of the engine)
feed/                  ITCH 5.0 reader, writer, replay and the generated day
tools/                 itch_replay, itch_synth, ob_pipeline
src/demo.cpp           one series end to end
tests/                 harness, scenarios, five Catch2 layers, the standalone runner
fuzz/                  fuzz targets for the ITCH reader and for the three books
bench/                 flow generator, latency harness, timer, hardware-counter reader
scripts/               benchmark runner, sweeps, plots, dashboard, format check, bare-metal run
docs/figures/          generated tables and figures
```

| Document | Contents |
|---|---|
| [ARCHITECTURE.md](ARCHITECTURE.md) | Components, operations, events, threads, the ITCH replay, complexity |
| [DECISIONS.md](DECISIONS.md) | Each design choice and the alternatives rejected (001–017) |
| [RESULTS.md](RESULTS.md) | How performance is measured and what was measured |
| [CHANGELOG.md](CHANGELOG.md) | Versions; the current one is in `include/ob/version.hpp` |

## Design

| | `MapBook` (baseline) | `FastBook` |
|---|---|---|
| Price levels | `std::map`, one node per level | Flat array indexed by tick offset |
| Best bid / ask | First or last map node | Three-tier bitmap, at most three bit scans |
| Queue at a level | `std::list`, one node per order | Intrusive list of 32-bit pool indices |
| Order storage | Default allocator | Pre-allocated pool of 32-byte slots |
| Id lookup | `std::unordered_map` | Open addressing, backward-shift deletion |
| Allocation per operation | Up to three | None |
| Cancel | O(1) expected | O(1) expected, no loop over orders |

The design is built around cancellation: most orders on a real exchange are cancelled, not
filled, so cancel is the operation the structures are chosen for. ARCHITECTURE.md describes
each component and DECISIONS.md records why it was chosen.

## Limitations

- **One real day, six symbols.** The ITCH replay has been run on one NASDAQ sample day.
  It checks executions of displayed orders in continuous trading; auction crosses and
  hidden orders are counted, not checked. Why 1.1% of executions were not first in line
  in feed order is explained by an inference, though the pattern itself is measured.
- **Benchmarks are from one laptop that was in use.** The Linux numbers are from WSL2, a
  virtual machine. Nothing was measured on bare-metal Linux or on an isolated core, and
  the hardware counters have not produced a result.
- **One instrument per book.** A venue would hold one book per series behind a router; the
  router is not here. The instrument is a European option series and the matching code never
  reads it ([DECISIONS.md 009](DECISIONS.md)).
- **The book is single-threaded.** The pipeline moves decoding and publishing to other
  threads; matching stays on one.
- **A halt is all or nothing.** Halted rejects every new order. There is no auction, no
  quotation-only period, and reopening just resumes.
- **Bounded price range.** Levels cover `[base, base + num_ticks)`, at most 262,144 ticks.
  Orders outside it are rejected (`PriceOutOfRange`).
- **Fixed capacity.** The pool is sized at construction. A full book rejects new limit orders
  (`CapacityExhausted`); IOC, FOK and market orders still match.
- **The event log only grows.** Rebuild replays it from the start; there are no snapshots.
- **Order id 0 is reserved** and rejected (`InvalidId`).

## Next

1. Run `scripts/bare_metal.sh` on a Linux machine with isolated cores, for latency without
   the laptop's noise and for the first hardware-counter numbers.
2. Reduce the cost of the id index on adds (RESULTS.md, capacity sweep).
3. Find out why a ring hop costs 0.4–0.7 µs here, and try batching.
4. Replay more ITCH days and symbols, and rank each level by order reference for every
   execution, not only for the exceptions.
5. An opening auction, so a halt can end the way an exchange ends one.

## References

- NASDAQ TotalView-ITCH 5.0 specification
- Larry Harris, *Trading and Exchanges*, ch. 4–7
- Ulrich Drepper, *What Every Programmer Should Know About Memory*

## License

MIT — see [LICENSE](LICENSE).
