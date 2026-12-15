# Benchmark results

All latencies are nanoseconds per operation.

Each table says which run produced it. Numbers are comparable within a table. They are not
comparable across tables taken on different days, because the machine is a laptop and its
state changes.

## Summary

`FastBook` against the conventional `std::map` book, same operations, same events, run of
15 December 2026 on a laptop that was in use (see Environment):

- **Cancel: 1.97× faster at the median** (range across five seeds 1.88×–2.04×), 1.67× at
  p99. Under Linux with glibc, 1.72×.
- **Add that rests: 1.60× at the median**, 1.94× at p99. Under Linux, 1.13×: the baseline's
  add is 100 ns quicker there, most likely because of the allocator.
- **Add that trades: 0.53× at the median. The baseline is faster**, by about 120 ns, on
  every seed and on both systems. At p99 the engine is 2.57× faster.
- **Reduce in place: level** (1.05×) at the median, and slower at p99 (0.70×).
- **Why the engine loses the median on trading adds:** its id index. The capacity sweep
  shows the engine's adds costing 100 ns with a small index and 290 ns with a large one,
  while its cancels do not move. Sized near the live book the engine would be level on
  trading adds and 3.7× ahead on resting ones; sized generously, as in the headline run,
  it pays about 100 ns per add.
- **Scaling:** median cancel is 108–208 ns from 59 to 8,033 resting orders for the engine
  and 174–375 ns for the baseline. Both are O(1); the oracle's scan reaches 43 µs.
- **On ITCH order streams** (deep book, capacity 262,144): for the real AAPL day the engine
  averages 205 ns a call against the baseline's 383 ns on Windows, and 244 ns against
  326 ns under Linux. For the generated day it is 200 ns against 274 ns on Windows and
  239 ns against 196 ns under Linux, where the baseline wins.
- **Three threads are slower than one:** 1.62 against 3.23 million messages a second, and
  a median of 1.9 µs against 0.4 µs. A ring hop costs more here than the work it moves.
- **Real data:** on NASDAQ's sample day of 30 December 2019, six symbols and 215,650 displayed executions, the exchange executed the order this engine had first in line 98.89% of the time and never one away from the best price. In all 2,400 exceptions the executed order had the lowest reference number at its price, so by time of receipt it was first in line; they cluster after the open and are consistent with orders ranked by a time the feed does not carry.
- **Not measured:** anything on bare-metal Linux, and any hardware counter.

## Environment

| | |
|---|---|
| CPU | Intel Core i7-13700H: 6 performance cores (12 threads) and 8 efficiency cores |
| Caches | 24 MiB L3, 11.5 MiB L2 in total |
| Memory | 16 GiB |
| OS | Windows 11 Home 10.0.26300. One section repeats the run under WSL2 (kernel 6.6, g++ 13.3, glibc 2.39) and says so |
| Compiler | g++ 16.2.0 (MSYS2 UCRT64) |
| Flags | `-std=c++23 -O2 -march=native -DNDEBUG` |
| Allocator (baseline only) | the UCRT heap, as shipped; `FastBook` does not allocate |
| Power | Mains power, Windows "Balanced" plan. Turbo and frequency scaling are on |
| Pinning | `--pin=4`: every run is held on logical CPU 4, a performance core, with the process in the High priority class. The core is not isolated. Its sibling hyperthread and every other core stay available to the rest of the system |
| Other load | Not quiet. Other desktop programs were using about a quarter of the machine's total CPU when the run started (24%) and at each stage boundary (25%). The run waited sixteen minutes for that to fall below 15% and it did not. The benchmark core is pinned and was not shared with a build or a test, but the caches and memory bandwidth were |
| Timer | TSC, calibrated against `steady_clock` at startup. A timed region opens with `lfence; rdtsc` and closes with `rdtscp; lfence`. An empty region measures about 35 ns; that is inside every sample and is not subtracted |

## Method

1. **Percentiles, not means.** p50, p99, p99.9, p99.99 and max.
2. **Each operation type separately.** Cancel, passive add, aggressive add and in-place
   reduce. An add is classified by what happened to it (it traded, so it is aggressive), not
   by what the generator intended.
3. **Warm-up is not recorded.** The first 10% of each run (200,000 operations) executes and is
   thrown away.
4. **Every book runs every seed for the same number of operations.** Seeds 1–5, 2,000,000
   operations each. For a given seed the three books receive the same operations and must emit
   the same events. `ob_bench` prints a checksum of its event stream and
   `scripts/run_bench.sh` stops if the books disagree, so this is checked on every run.
5. **The order of the books rotates from seed to seed**, so drift in the machine's state does
   not always fall on the same book.
6. **Only the engine call is timed.** Choosing a cancel target, tracking live orders and
   recording the sample all happen outside the timed region, and the region's edges are
   serialised so that out-of-order execution cannot pull that work inside it.

Two kinds of table follow, and they answer different questions:

- The **speedup table** divides the baseline by the engine separately for each seed, where
  both did identical work, and reports the median and range of those five ratios.
- The **percentile table** shows each book's median run, chosen by cancel p50. The rows for
  different books can come from different seeds, so dividing one row by another is not the
  speedup. Use the speedup table for that.

### Workload

Synthetic flow from `bench/generator.hpp`. Every run prints its parameters.

| Parameter | Value | Why |
|---|---|---|
| Cancel ratio | 0.90 per add | About nine in ten resting orders are cancelled, not filled. It is a ratio per add, not a share of messages: a book where 90% of messages were cancels would empty. The resulting message mix is about cancel 45%, add, rests 48%, add, trades 5%, reduce in place 2% |
| Aggressive fraction | 0.10 of submits | Most orders rest; a minority cross |
| Prices | Geometric distance from the touch | Uniform prices would give a flat book and better cache behaviour than a real one |
| Sizes | 1 + geometric (mean about 4); 3% are 50–500 lots | Many small orders and a few that sweep several levels |
| Book size | about 200 resting orders over roughly 50 levels a side | The generator refills below 4 × depth |
| Band and capacity | 16,384 ticks, 65,536 orders | |
| Order ids | Sequential from 1 | Exchange order references are also close to sequential |
| Operations | 2,000,000 per run, every book | |

Cancel and reduce targets are always live orders, so those samples time the operation and not
its rejection path.

## Speedup over the `std::map` baseline

Run of 15 December 2026: seeds 1–5, 2,000,000 operations per run, all three books on every seed, pinned to logical CPU 4, under the load described in Environment. The three books printed the same event-stream checksum for every seed.

| Operation | Percentile | map | fast | Speedup | Range across seeds |
|---|---|---|---|---|---|
| cancel | p50 | 226 | 114 | 1.97× | 1.88×–2.04× |
| cancel | p99 | 526 | 308 | 1.67× | 1.43×–2.02× |
| cancel | p99.9 | 713 | 430 | 1.55× | 1.26×–2.23× |
| add_passive | p50 | 376 | 235 | 1.60× | 1.45×–2.62× |
| add_passive | p99 | 832 | 420 | 1.94× | 1.65×–2.13× |
| add_passive | p99.9 | 1,178 | 1,899 | 1.03× | 0.52×–1.41× |
| add_aggressive | p50 | 123 | 241 | 0.53× | 0.47×–0.64× |
| add_aggressive | p99 | 1,270 | 485 | 2.57× | 2.17×–2.79× |
| add_aggressive | p99.9 | 2,040 | 1,565 | 1.30× | 0.83×–2.03× |
| reduce | p50 | 98 | 92 | 1.05× | 1.05×–1.08× |
| reduce | p99 | 149 | 159 | 0.70× | 0.53×–1.32× |
| reduce | p99.9 | 278 | 330 | 0.69× | 0.64×–1.01× |

Read by row:

- **Cancel** is 1.9–2.0× faster at the median on every seed and 1.4–2.0× at p99. This is
  the operation the structures were chosen for, and it is 45% of the flow.
- **Add, rests** is 1.5–2.6× faster at the median and about 1.9× at p99. At p99.9 there is
  no difference that survives the seed-to-seed range (0.52×–1.41×).
- **Add, trades** is the row that goes the other way: the baseline's median is 123 ns and
  the engine's is 241 ns, on every seed (0.47×–0.64×). At p99 the order reverses, 1,270 ns
  against 485 ns. The capacity sweep below explains the median: with a small id index the
  two books are level on this operation, and the engine's cost rises with the size of the
  index. The baseline's p99 has not been investigated; freeing list and map nodes as
  levels empty is the obvious candidate.
- **Reduce in place** is the same work in both books, a lookup and a subtraction: level at
  the median (1.05×), and the engine is slower at p99 and p99.9 on most seeds (medians 0.70×
  and 0.69×, with a range that crosses 1.00×). That fits the engine's lookup going through
  a hashed index and the baseline's through consecutive buckets, but it was not isolated.

Whole-run throughput, which includes the harness and the timer, was 1.32–1.46 million
operations a second for `FastBook` and 1.09–1.18 million for `MapBook`.

### The same run under Linux

The same sources, built by CMake in Release mode (`-O3 -march=native -DNDEBUG`) with g++ 13.3
against glibc 2.39, and run under WSL2 on the same machine straight after the Windows run:
seeds 1–5, 2,000,000 operations, virtual CPU 4. So the compiler version, the optimisation
level, the C library and the allocator all differ from the Windows build, and the machine
underneath is virtual.

| Operation | Percentile | map | fast | Speedup | Range across seeds |
|---|---|---|---|---|---|
| cancel | p50 | 196 | 112 | 1.72× | 1.66×–1.87× |
| cancel | p99 | 511 | 333 | 1.51× | 1.33×–1.74× |
| cancel | p99.9 | 967 | 654 | 1.49× | 1.20×–2.32× |
| add_passive | p50 | 273 | 243 | 1.13× | 1.08×–1.19× |
| add_passive | p99 | 590 | 463 | 1.27× | 1.19×–1.53× |
| add_passive | p99.9 | 1,181 | 2,204 | 0.64× | 0.42×–1.18× |
| add_aggressive | p50 | 138 | 248 | 0.55× | 0.54×–0.64× |
| add_aggressive | p99 | 1,208 | 543 | 2.23× | 1.94×–2.57× |
| add_aggressive | p99.9 | 2,038 | 2,070 | 1.26× | 0.97×–1.54× |
| reduce | p50 | 108 | 110 | 0.97× | 0.96×–1.02× |
| reduce | p99 | 273 | 310 | 0.75× | 0.65×–1.02× |
| reduce | p99.9 | 676 | 661 | 1.02× | 0.70×–1.17× |

The engine's own medians are within 20 ns of the Windows ones. The baseline's change: its
resting add is 273 ns here against 376 ns on Windows, so the engine's lead on that row is
1.13× instead of 1.60×, and cancel is 1.72× instead of 1.97×. The operation where the
baseline wins is unchanged (0.55×). The baseline allocates on every resting add and the
engine never does, so the allocator is the likely reason, but it was not isolated from
the other differences between the two builds.

The generated ITCH day from the section below, under the same Linux build, quickest of five
passes:

```
call              n | fast p50      p99    p99.9 |  map p50      p99    p99.9 | map/fast p50
add         1088687 |      239      434      801 |      180      354      634 | 0.75x
execute      750689 |      241      444      802 |      153      354      636 | 0.63x
cancel       578419 |      204      484      741 |      208      572     1278 | 1.02x
reduce       175946 |      173      458      768 |      133      444      816 | 0.77x
mean per call: fast 239 ns, map 196 ns (nanoseconds, quickest of 5 passes)
```

Here the baseline is faster on three of the four calls and on average (196 ns a call
against 239 ns); on Windows the same stream has the engine ahead, 200 ns against 274 ns.
This stream runs with capacity 262,144, so an 8 MiB id index, for about 6,000 resting
orders, which the capacity sweep shows to be a slow setting for the engine's adds. With a
quicker baseline under Linux, that is enough to reverse the result.

The real AAPL stream, at the same capacity, does not reverse: the engine is ahead on both
systems (see "Timing on the real stream"). The two streams differ in depth (up to 27,091
orders resting against about 6,000) and in how long orders live; which difference
matters was not isolated.

## Percentiles

Each book's median run of five by cancel p50 (naive: seed 1, map: seed 2, fast: seed 3).

| Operation | Engine | Samples | p50 | p99 | p99.9 | p99.99 | max |
|---|---|---|---|---|---|---|---|
| cancel | naive | 812,280 | 712 | 2,011 | 3,239 | 13,607 | 1,528,373 |
| cancel | map | 812,585 | 226 | 526 | 713 | 8,863 | 80,447 |
| cancel | fast | 812,590 | 114 | 310 | 488 | 3,370 | 54,339 |
| add_passive | naive | 859,530 | 1,334 | 2,177 | 4,742 | 21,037 | 1,516,945 |
| add_passive | map | 859,484 | 377 | 837 | 1,178 | 10,154 | 74,949 |
| add_passive | fast | 859,360 | 242 | 428 | 2,713 | 8,328 | 1,200,906 |
| add_aggressive | naive | 95,718 | 1,224 | 2,541 | 4,273 | 19,404 | 136,934 |
| add_aggressive | map | 95,318 | 123 | 1,270 | 2,040 | 11,534 | 30,485 |
| add_aggressive | fast | 95,558 | 245 | 506 | 2,703 | 8,477 | 14,056 |
| reduce | naive | 32,472 | 1,082 | 2,649 | 4,531 | 11,049 | 26,474 |
| reduce | map | 32,613 | 98 | 149 | 278 | 407 | 46,835 |
| reduce | fast | 32,492 | 94 | 249 | 439 | 4,012 | 8,782 |

![percentiles](docs/figures/latency_percentiles.png)
![tail](docs/figures/latency_tail.png)

The oracle is here for scale, not as a comparison: its cancel is a linear scan and its
figures grow with the book (next section). The maxima are the machine, not the books: one
`FastBook` passive add took 1.2 ms and one oracle cancel 1.5 ms, which is a scheduler or
interrupt event landing inside a timed region.

## Scaling

### Cancel latency against book size

`scripts/sweep_depth.py`, seed 1, target depth 10 to 2,000 levels a side. `map` and `fast` run
400,000 operations each on the identical stream. `naive` runs 60,000, because its cancel cost
grows with the book, so its resting count at the end of the run differs slightly.

![cancel latency vs book size](docs/figures/latency_vs_depth.png)

| Depth | Resting orders | Engine | cancel p50 | p99 | p99.9 |
|---|---|---|---|---|---|
| 10 | 46 | naive | 324 | 757 | 922 |
| 10 | 59 | map | 174 | 385 | 514 |
| 10 | 59 | fast | 110 | 297 | 415 |
| 25 | 116 | naive | 465 | 1,202 | 1,475 |
| 25 | 134 | map | 202 | 421 | 508 |
| 25 | 134 | fast | 108 | 272 | 356 |
| 50 | 202 | naive | 699 | 1,911 | 2,547 |
| 50 | 251 | map | 217 | 456 | 592 |
| 50 | 251 | fast | 112 | 258 | 332 |
| 100 | 431 | naive | 1,048 | 3,008 | 5,233 |
| 100 | 402 | map | 191 | 459 | 563 |
| 100 | 402 | fast | 120 | 268 | 360 |
| 250 | 1,041 | naive | 2,072 | 6,461 | 11,205 |
| 250 | 1,004 | map | 196 | 458 | 582 |
| 250 | 1,004 | fast | 116 | 284 | 391 |
| 500 | 1,999 | naive | 4,378 | 12,801 | 19,059 |
| 500 | 2,012 | map | 207 | 467 | 623 |
| 500 | 2,012 | fast | 118 | 326 | 504 |
| 1,000 | 4,001 | naive | 13,524 | 42,086 | 59,569 |
| 1,000 | 4,008 | map | 260 | 556 | 846 |
| 1,000 | 4,008 | fast | 208 | 463 | 661 |
| 2,000 | 8,019 | naive | 43,073 | 102,713 | 157,962 |
| 2,000 | 8,033 | map | 375 | 801 | 2,945 |
| 2,000 | 8,033 | fast | 186 | 404 | 548 |

| Depth | Resting orders | map p50 | fast p50 | map ÷ fast p50 | map p99 | fast p99 | map ÷ fast p99 |
|---|---|---|---|---|---|---|---|
| 10 | 59 | 174 | 110 | 1.58× | 385 | 297 | 1.30× |
| 25 | 134 | 202 | 108 | 1.87× | 421 | 272 | 1.55× |
| 50 | 251 | 217 | 112 | 1.94× | 456 | 258 | 1.77× |
| 100 | 402 | 191 | 120 | 1.59× | 459 | 268 | 1.71× |
| 250 | 1,004 | 196 | 116 | 1.69× | 458 | 284 | 1.61× |
| 500 | 2,012 | 207 | 118 | 1.75× | 467 | 326 | 1.43× |
| 1,000 | 4,008 | 260 | 208 | 1.25× | 556 | 463 | 1.20× |
| 2,000 | 8,033 | 375 | 186 | 2.02× | 801 | 404 | 1.98× |

Nanoseconds per `cancel`.

From 59 to 8,033 resting orders, `FastBook`'s median cancel stays between 108 and 208 ns
and `MapBook`'s between 174 and 375 ns; the ratio is between 1.25× and 2.02× with no trend.
The oracle goes from 324 ns to 43 µs. Both hashed books are O(1) in the number of orders,
which is what the figure shows; neither is flat, because a larger book is spread over more
memory. The 1,000-level row, where `FastBook` is slower than at 2,000, is one run on one
seed on a loaded machine and should not be read as a feature of the engine.

### Latency against configured capacity

`scripts/sweep_capacity.py`, seed 1, 400,000 operations. The book holds the same orders in
every row; only the memory `FastBook` reserves for them changes. For `MapBook` the capacity
only sizes a bucket array, so it is the control.

| Capacity | FastBook id index | Engine | cancel p50 | add_passive p50 | add_aggressive p50 | reduce p50 | cancel p99 |
|---|---|---|---|---|---|---|---|
| 2,048 | 64 KiB | map | 227 | 373 | 127 | 97 | 530 |
| 2,048 | 64 KiB | fast | 108 | 102 | 133 | 84 | 175 |
| 8,192 | 256 KiB | map | 215 | 359 | 113 | 97 | 443 |
| 8,192 | 256 KiB | fast | 110 | 114 | 143 | 88 | 216 |
| 32,768 | 1 MiB | map | 215 | 362 | 112 | 97 | 443 |
| 32,768 | 1 MiB | fast | 111 | 117 | 143 | 90 | 182 |
| 131,072 | 4 MiB | map | 219 | 365 | 117 | 97 | 480 |
| 131,072 | 4 MiB | fast | 116 | 241 | 245 | 95 | 293 |
| 524,288 | 16 MiB | map | 211 | 366 | 120 | 97 | 480 |
| 524,288 | 16 MiB | fast | 114 | 273 | 275 | 93 | 293 |
| 2,097,152 | 64 MiB | map | 218 | 363 | 116 | 97 | 468 |
| 2,097,152 | 64 MiB | fast | 114 | 288 | 291 | 95 | 292 |

Nanoseconds per operation; 251 resting orders at the end of every run, identical operation stream at every capacity (seed 1, 400,000 operations).

This is the least favourable result for the engine and the most useful one.

`FastBook`'s cancel and reduce do not care about capacity (108–116 ns and 84–95 ns across a
thousandfold range). Its adds do: a passive add goes from 102 ns with a 64 KiB id index to
288 ns with a 64 MiB one, and an aggressive add from 133 ns to 291 ns. The step is between
1 MiB and 4 MiB, which is where the index stops fitting in this core's 1.25 MiB L2 cache.
`MapBook` is flat in every column, as a control should be.

The mechanism is the id index. Ids are scrambled before indexing, so each new id lands in
an effectively random slot, and an add has to read that slot to rule out a duplicate
before it does anything else. A cancel looks up an id that was written recently, so its
slot is still cached; an add touches a slot nobody has touched for a long time. The
baseline's `std::unordered_map` hashes an integer to itself, so with sequential ids each
add lands in the bucket next to the previous one.

Consequences:

- The headline runs use capacity 65,536 (a 2 MiB index) for a book that holds about
  200 orders. That choice costs the engine about 100 ns on every add. With the index
  sized near the live book, the engine's passive add is 3.7× faster than the baseline's
  (102 ns against 373 ns) and aggressive adds are level (133 against 127).
- So the engine has a tuning parameter that the baseline does not, and a deployment has to
  pick capacity for the worst day, not the typical one.
- Sequential ids are the baseline's best case. Ids scattered over a wide range would cost
  `MapBook` its locality and leave `FastBook` unchanged. That run has not been done.

An index that kept sequential ids in neighbouring slots, or one sized by live orders
instead of by capacity, would remove most of this. Neither has been built.

### Latency against cancel ratio

Not run. `--cancel-ratio` exists; the sweep from 0.5 to 0.99 has not been done.

## ITCH replay

`tools/itch_replay` reads NASDAQ TotalView-ITCH 5.0 and replays one symbol through the book
(ARCHITECTURE.md section 7, DECISIONS.md 016). ITCH is the exchange's output: it says which
resting order was executed, not what the incoming order was. So for every execution the
replay asks whether the executed order is the one this book has first in line at the best
price. If it is, the replay sends the matching order through the engine and requires the
same fill. If it is not, it counts a divergence and applies the exchange's outcome.

### A real day: NASDAQ, 30 December 2019

NASDAQ's public sample file `12302019.NASDAQ_ITCH50.gz` (3.5 GB compressed; 8.25 GB and
268,744,780 messages uncompressed) was read end to end with no framing error. Six of the
most active symbols were replayed, each through its own `FastBook` with a one-cent tick:

| Symbol | Orders | Executions checked | First in line, same fill | At the best price, not first | Away from the best price |
|---|---|---|---|---|---|
| AAPL | 795,712 | 60,203 | 59,552 (98.92%) | 651 | 0 |
| MSFT | 630,899 | 34,739 | 33,664 (96.91%) | 1,075 | 0 |
| AMD | 733,505 | 36,922 | 36,511 (98.89%) | 411 | 0 |
| MU | 421,981 | 21,513 | 21,404 (99.49%) | 109 | 0 |
| QQQ | 1,221,096 | 21,075 | 20,921 (99.27%) | 154 | 0 |
| SPY | 1,109,146 | 41,198 | 41,198 (100.00%) | 0 | 0 |
| **All six** | 4,912,339 | 215,650 | **213,250 (98.89%)** | 2,400 | 0 |

On 215,650 executions of displayed orders, **the exchange executed the order this
engine had first in line 98.89% of the time, and never executed an order away from the
best price.** Price priority held without exception. Time priority held except for
2,400 executions, which are looked at below.

Across the six symbols and 4,912,339 orders, every message applied cleanly: no reference
the replay had not seen, no execution or cancel for more than was open, no engine event
other than the expected one, and an empty book at the end of the day, as the feed says.
93 orders could not be placed on a one-cent book covering $0 to $2,621 (sub-cent
prices, and quotes far from the market) and were tracked off the book.

Two kinds of message are counted and not checked, because a continuous book cannot
reproduce them: 4,970 executions at a price other than the order's own (`C`, auction
crosses mostly), and 29,329 trades of non-displayed orders (`P`), which never touch
the displayed book.

#### The 2,400 exceptions

Each is an execution at the best price of an order that was not the one this book had
first. They are not spread through the day. Exceptions out of executions checked, for
every half hour that had any (SPY had none):

| Half hour from | AAPL | MSFT | AMD | MU | QQQ | Exceptions |
|---|---|---|---|---|---|---|
| 09:30 | 451 of 9,632 | 911 of 7,862 | 411 of 9,927 | 109 of 5,783 | 154 of 4,456 | 2,036 |
| 10:00 | 42 of 6,942 | 164 of 4,395 | – | – | – | 206 |
| 11:30 | 118 of 4,361 | – | – | – | – | 118 |
| 13:30 | 40 of 3,853 | – | – | – | – | 40 |

- 2,036 of them (85%) are in the half hour after the 9:30
  open, and 93% in the first hour.
- None involves an order created by a replace, on either side. The replay treats a replace
  as a cancel and a new order at the back of the queue; that is not the cause.
- In every one, the executed order appeared in the feed after the market-open event. In
  81% of them the order this book had ahead of it had been displayed
  since before the open.
- **In all 2,400 of them the executed order has a lower order reference number
  than the order this book had first, and the lowest of any order resting at its price.**

The ITCH specification says a reference number is assigned to an order when it is received.
If references count upward through the day, which is how they look in this file, then in
every one of these cases the exchange executed the order it had received first at that
price: ranked by time of receipt, the executed order was first in line all 2,400
times. The feed simply showed it joining the book later than the order this replay had
put ahead of it.

That is what an order entered before 9:30 for the regular session would look like: held
until the open, then placed on the book with the priority of its entry time. ITCH gives
the time an order became visible, not the time it is ranked by, so a replay that queues
orders in feed order will get exactly these wrong, and the engine's matching is not what
differs.

What is measured and what is inferred: that the exceptions are all earliest-received
orders is measured. Why they reach the feed late is an inference; nothing in the feed
states an order's ranking time, and it has not been checked against NASDAQ's rule book.
The check by reference number was made for the exceptions only, not for the
213,250 executions that already agreed. SPY, the one symbol here that is not
listed on NASDAQ, has no exceptions at all.

The full report for one symbol, as the tool prints it:

```
read 268744780 messages, 8251407909 bytes
parse and replay took 225.66 s (1.2 million messages/s)

symbol AAPL, tick = 100 price units, band = [0, 262144) ticks
messages: add 698744, executed 60203, executed-with-price 340, cancel 1467, delete 654457, replace 96968, hidden trade 7178, trading action 1

orders entering the book: 795712
  rested on the book              795689   99.997%
  parked: would cross                  0    0.000%
  parked: not a whole tick            13    0.002%
  parked: outside the band            10    0.001%
  parked: book full                    0    0.000%
  most orders resting at once: 27091

executions at the display price (E), whole day:
  checked                          60203
  first in line, same fill         59552   98.919%
  not first in line                  651    1.081%
  not at the best price                0    0.000%
  shares matched                 4993802 of 5038952

executions at the display price (E), market hours only:
  checked                          59754
  first in line, same fill         59103   98.911%
  not first in line                  651    1.089%
  not at the best price                0    0.000%
  shares matched                 4960399 of 5005549

when the "not first in line" executions happened:
  09:30  checked     9632  not first    451    4.682%
  10:00  checked     6942  not first     42    0.605%
  11:30  checked     4361  not first    118    2.706%
  13:30  checked     3853  not first     40    1.038%
of those 651:
  executed order has the lower reference number      651
    ...the lowest of any order at its price            651
  executed order came from a replace (U)               0
    ...a replace that kept its price                   0
  executed order joined before the open                0
  order the book had first came from a replace         0
    ...a replace that kept its price                   0
  order the book had first joined before the open    577

not checkable against a continuous book:
  executed at another price (C)        340  (34 marked non-printable)
  executions of parked orders            0
  hidden-order trades (P)             7178

feed problems: unknown reference 0, duplicate reference 0, over-quantity 0, invalid 0
engine events other than expected: 0

first 20 divergences:
  09:30:12.330179669 ref 3559857 at 28929 ticks: not first in line (best 28929, first in line 7813621)
  09:30:13.154196871 ref 2909981 at 28925 ticks: not first in line (best 28925, first in line 8444169)
  09:30:13.154196871 ref 3416785 at 28925 ticks: not first in line (best 28925, first in line 8444169)
  09:30:13.154196871 ref 5465337 at 28925 ticks: not first in line (best 28925, first in line 8444169)
  09:30:13.154196871 ref 5982249 at 28925 ticks: not first in line (best 28925, first in line 8444169)
  09:30:13.154196871 ref 6598217 at 28925 ticks: not first in line (best 28925, first in line 8444169)
  ... 14 more

final book: 0 orders resting, 0 parked; agrees with the feed order by order
```

#### Timing on the real stream

The replay records the calls it makes, so the same stream can be timed on both books. AAPL,
pinned to CPU 4, quickest of five passes, capacity 262,144 and a 262,144-tick band, on the
machine described in Environment:

```
pinned=cpu4
command stream: 1609101 calls; timer lfence+rdtsc..rdtscp+lfence, overhead 35.6 ns per call (included, not subtracted)
event stream checksum: fast ef5ebad590aada39, map ef5ebad590aada39 (identical)
call              n | fast p50      p99    p99.9 |  map p50      p99    p99.9 | map/fast p50
add          795689 |      256      479     2414 |      437     1227     3013 | 1.71x
execute       59552 |      262      511     1875 |      269      923     1574 | 1.03x
cancel       752209 |      122      426      775 |      217      761     1404 | 1.78x
reduce         1651 |      119      491      885 |      145      613     1091 | 1.21x
mean per call: fast 205 ns, map 383 ns (nanoseconds, quickest of 5 passes)
```

`FastBook` is 1.7–1.8× faster at the median on add and on cancel, which are 96% of the
calls; level on the taker order that reproduces an execution (1.03×); and 1.2× on reduce.
The mean over all calls is 205 ns against 383 ns. This book is far deeper than the
synthetic benchmark's (up to 27,091 orders resting), and its capacity of 262,144 puts the
id index at 8 MiB, in the range the capacity sweep shows to be slow for adds.

The same stream under Linux (the WSL2 build described in "The same run under Linux"),
virtual CPU 4, quickest of five passes:

```
pinned=cpu4
command stream: 1609101 calls; timer lfence+rdtsc..rdtscp+lfence, overhead 47.9 ns per call (included, not subtracted)
event stream checksum: fast ef5ebad590aada39, map ef5ebad590aada39 (identical)
call              n | fast p50      p99    p99.9 |  map p50      p99    p99.9 | map/fast p50
add          795689 |      277      555     2026 |      310     1196     3997 | 1.12x
execute       59552 |      280      614     2270 |      240      960     2510 | 0.86x
cancel       752209 |      125      527      951 |      185      840     1843 | 1.48x
reduce         1651 |      145      647      914 |      159      879     2115 | 1.10x
mean per call: fast 244 ns, map 326 ns (nanoseconds, quickest of 5 passes)
```

The engine is ahead on average here too, 244 ns a call against 326 ns: 1.48× on cancel and
1.12× on add, and slower on the taker order (0.86×). The baseline's add is 310 ns against
437 ns on Windows, the same shift as in the synthetic benchmark.

### A generated day

`tools/itch_synth` drives random order flow through a `FastBook` and writes what an
exchange would publish about it, with system events, a second symbol, a trading-action
message and hidden-order trades mixed in. It exists so the reader and the replay can be
tested without a 3.5 GB download; the CMake tests and the fuzzers' seed files use it. A
day of 2,000,000 actions:

```
symbol=OBSYN seed=7 operations=2000000
messages=2482591 bytes=82570036 adds=911208 executions=750689 cancels=175946 deletes=400940 replaces=177479 resting_at_end=5986
```

```
executions at the display price (E), whole day:
  checked                         750689
  first in line, same fill        750689  100.000%
  not first in line                    0    0.000%
  not at the best price                0    0.000%
  shares matched               189512725 of 189512725

final book: 5986 orders resting, 0 parked; agrees with the feed order by order

pinned=cpu4
command stream: 2593741 calls; timer lfence+rdtsc..rdtscp+lfence, overhead 35.0 ns per call (included, not subtracted)
event stream checksum: fast 71a359122c166882, map 71a359122c166882 (identical)
call              n | fast p50      p99    p99.9 |  map p50      p99    p99.9 | map/fast p50
add         1088687 |      217      371      527 |      323      606      781 | 1.49x
execute      750689 |      221      380      536 |      208      392      535 | 0.94x
cancel       578419 |      171      387      547 |      255      496      811 | 1.49x
reduce       175946 |      153      357      524 |      140      352      564 | 0.92x
mean per call: fast 200 ns, map 274 ns (nanoseconds, quickest of 5 passes)
```

All 2,482,591 messages are read, every execution is first in line, and the final
book matches order by order. That is the engine agreeing with itself, so it tests the
reader and the replay's bookkeeping and nothing about the exchange's rules.

Timed the same way on this generated stream (about 6,000 orders resting, capacity
262,144), `FastBook` is 1.49× faster at the median on add and on cancel and slightly
slower on the taker order (0.94×) and on reduce (0.92×); the mean is 200 ns a call against
274 ns. Under Linux the order reverses on this stream (see "The same run under Linux").

## Three threads

`tools/ob_pipeline` (DECISIONS.md 017) runs the benchmark's order flow, encoded as 28-byte
messages, two ways. On one thread, each message is decoded, matched and its events encoded
before the next is read. On three threads, a reader decodes, a matcher owns the book, and a
publisher encodes, joined by two single-producer single-consumer rings of 4,096 slots, each
thread pinned to a different performance core (logical CPUs 2, 4 and 6) and busy-waiting.
Every run checks that the three-thread event stream has the same checksum as the
one-thread stream.

Two questions, two kinds of run. *Saturated*: the reader goes as fast as it can, which
measures throughput. *Paced*: messages are due at a fixed rate, and a message's latency is
counted from when it was due, not from when the reader got to it, so a stall shows up in
every message that waited behind it.

```
order flow: 1297429 messages (generated), 28 bytes each on the wire
hardware threads: 20; cpus reader/matcher/publisher: 2/4/6 (-1 = unpinned); ring capacity 4096; waiting: busy-spin
timer: lfence+rdtsc..rdtscp+lfence, 2.918 ticks per ns

saturated (quickest of 5):
  one thread         3.23 million messages/s  (310 ns per message)
  three threads      1.62 million messages/s  (618 ns per message)  0.50x
  ring found full: reader 2881925 times, matcher 77597 times

paced at 806681 messages/s (a quarter of the one-thread throughput), nanoseconds:
                                            p50        p99      p99.9
  one thread: arrival to published          410   29715419   38298526
  three threads: arrival to published       1887    3421888   10191885
    reader -> matcher ring                  437    1522183    4363618
    match and emit                          518       1071       3506
    matcher -> publisher ring               687    2641424    4628788
  kept up: one thread 806679/s, three threads 806060/s

event stream checksum 935da153181dad00: identical in every run
```

The paced part of the same run at a fixed 100,000 messages a second:

```
paced at 100000 messages/s (--rate), nanoseconds:
                                            p50        p99      p99.9
  one thread: arrival to published          482      10724    2765987
  three threads: arrival to published       1830   10971700   34483713
    reader -> matcher ring                  431     548538    1636682
    match and emit                          545       1077       4306
    matcher -> publisher ring               670     585927    1954377
  kept up: one thread 100000/s, three threads 99990/s
```

**Three threads are slower than one for this workload**, at half the throughput (0.50×) and
with a median latency of 1.9 µs against 0.4–0.5 µs.

- One thread spends 310 ns on a message, all of it: decode, match, encode, checksum. That
  is less than one ring hop costs here. The median hop is 0.44 µs into the matcher and
  0.69 µs out of it, so the pipeline adds about 1.1 µs of transport to roughly 0.5 µs of
  matching.
- The reader found its ring full 2.9 million times and the matcher 78 thousand times, so
  the matcher is the stage that limits the pipeline, as it should be. But the matcher
  manages 1.62 million messages a second, when a single thread doing the matcher's work
  plus the other two stages manages 3.23 million. Popping from one ring and pushing events
  into another costs the matcher more than the decoding and encoding it was relieved of.
- The tails say nothing about the design. At 807,000 messages a second the one-thread p99
  is 30 ms and the three-thread p99 is 3.4 ms; at 100,000 a second it is 11 µs against
  11 ms. A p99 measured in milliseconds is a thread losing its core, and with a quarter of
  the machine busy that happened to whichever run was unlucky. Three threads need three
  cores to stay undisturbed at once, which a laptop in use does not give.

What this does and does not settle. Splitting the stages does not pay when a stage is a few
hundred nanoseconds of work; it would pay when reading or publishing blocks or is much
heavier than matching (a socket, a disk, a slow consumer), which is the usual reason for the
layout and is not modelled here. A hop of 0.4–0.7 µs is also more than moving a cache line
between two cores should cost. It includes two timer reads of about 35 ns each, and it was
measured on a machine that was neither idle nor isolated, but the ring has not been
profiled and batching (taking everything available in one pop) has not been tried. That is
the first thing to look at with `scripts/bare_metal.sh --pipeline=A,B,C` on isolated cores.

## Correctness

A latency figure means nothing if the books disagree about what happened.

What was run on the tree these numbers come from, and where. "Local" is the machine above:
g++ 16.2 on Windows for the standalone runner, and g++ 13.3 under WSL2 for the CMake and
Catch2 suite.

| Check | Where | Result |
|---|---|---|
| Standalone runner at full size (`ob_check 10000 300 1000000`): component tests, every scenario on all three books, and the layers below | Local, `-O2` | 253 / 253 pass |
| The same runner with libstdc++ debug checks (`-D_GLIBCXX_DEBUG`) at CI size | Local | 253 / 253 pass |
| Property sequences | Local | 10,000 sequences × 300 operations × 3 books; all invariants held after every operation |
| Differential, `FastBook` vs `NaiveBook` and vs `MapBook` | Local | 1,000,000 operations per pair, half under each self-trade policy; event streams equal after every operation, state compared every 256 |
| Rebuild from the event log | Local | 2,500 random sequences: a book rebuilt from the log of the first half equals the original (state, depth, front of queue), then both take the second half and emit the same events |
| Allocations, `FastBook` | Local | 0 over 100,000 operations after warm-up, and 0 during a rebuild, counted by a replacement `operator new` |
| CMake + Catch2, release | Local (WSL2) | 29 / 29 tests pass |
| CMake + Catch2, ASan + UBSan | Local (WSL2) | 29 / 29 tests pass |
| Ring and pipeline under ThreadSanitizer | Local (WSL2) | Pass, no report. With the ring's orderings weakened to relaxed the same test reports a data race, so the check does see the thing it is there for |
| Benchmark streams | Local | For every seed, the three books printed the same event-stream checksum |
| Fuzz targets, mutation driver (g++) | Local | 300,000 mutated inputs each for `fuzz_itch` (from a generated seed file) and `fuzz_book`, with libstdc++ assertions on: no failure. The CTest smoke runs (20,000 each) pass under WSL2 |
| ITCH reader and replay on a real file | Local | NASDAQ's sample day, 268,744,780 messages: no framing error. Six symbols replayed: no unknown reference, no over-quantity, no engine event other than the expected one, final book equal to the feed's |
| Clang builds, the fuzz targets under libFuzzer, the coverage job | GitHub Actions | Not run locally: there is no clang on this machine. They run on every push; the badge in the README shows the latest result |
| Line coverage of `include/ob`, `baseline`, `feed`, `tools/pipeline.hpp` from the standalone runner | Local, gcovr | 90% of lines, 69% of branches |

The fuzzers were also checked the other way round: with one comparison in `NaiveBook`
changed (`<=` to `<` in modify), `fuzz_book` stops on a mismatch, and the unmodified build
next to it runs clean.

Invariants checked after every operation in the property layer:

- The book is never crossed.
- Conservation: every accepted lot is resting, traded, cancelled or discarded, reconstructed
  from the event stream alone and reconciled against the book.
- Every order entry ends with exactly one `Accepted`, `Done` or `Rejected`, and the
  quantities in its events add up to the quantity entered.
- No trade is between two orders of the same non-zero owner.
- While halted, nothing is accepted and nothing trades.
- Every id resolves to a live resting order.
- Every level's cached aggregate equals the sum of its orders.
- No empty level stays active, and the FIFO links are consistent in both directions.

## Optimisation history

One row per change, including changes that did not help.

| # | Change | Hypothesis | Cancel p50 before | after | Δ | Kept |
|---|---|---|---|---|---|---|
| 1 | Drop the stored `price` from `FastOrder` (40 B to 32 B) | The field duplicates `base + tick`; without it two orders fit in a cache line | 152 | 140 | −7.9% | Yes |

**These figures are from August 2026 and used the previous timer**, a bare `rdtsc` at each
edge. That timer added a roughly constant amount to cancel and reduce samples and missed some
cache-miss time at the end of adds (see Threats to validity), so the before/after difference
is still a like-for-like comparison but the absolute values do not match the tables above.

### 1. Packing `FastOrder` to 32 bytes

`FastOrder` stored both `price` and `tick`, and a resting order's price is `base + tick`.
Dropping `price` takes the slot from 40 to 32 bytes, two per cache line, fixed by a
`static_assert`.

Five seeds × 2,000,000 operations, before and after back to back, medians across seeds:

| Operation | p50 before | p50 after | Δ | p99 before | p99 after | Δ |
|---|---|---|---|---|---|---|
| cancel | 152 | 140 | −7.9% | 437 | 428 | −2.1% |
| add_passive | 154 | 126 | −18.2% | 424 | 393 | −7.3% |
| add_aggressive | 245 | 235 | −4.1% | 681 | 629 | −7.6% |
| reduce | 91 | 90 | −1.1% | 323 | 349 | +8.0% |

Kept. The effect is small and consistent: 41 of 58 paired per-seed comparisons were faster
(sign test, p ≈ 0.002). Passive add gains most, which fits the mechanism, since it writes one
field fewer into a newly acquired slot.

The p99.9 columns moved by −46% (passive add) and −33% (aggressive add). That is not claimed
as a gain: the per-seed differences range from −1,342 ns to +9 ns on the same configuration,
which is larger than the effect. Reduce p99 moved by +8%, also inside the seed-to-seed spread.

## Hardware counters

`ob_bench --counters` reads cycles, instructions, cache references, cache misses and branch
misses through `perf_event_open` over the measured region only. It has not produced a result
yet. Under WSL2 the call fails:

```
counters unavailable: perf_event_open failed: No such file or directory — software events
work, so perf_event_open is permitted; the hardware PMU is not exposed to this kernel
(expected under WSL2 and most VMs). Run on bare metal for counters.
```

A software event opens successfully, so permissions are not the problem; Hyper-V does not pass
the performance monitoring unit to the guest. This needs a bare-metal Linux boot. Until then
every statement here about caches is an inference from timing, not a measured miss count.

`scripts/bare_metal.sh` is the run for that machine: it records the environment, warns about
anything that makes the numbers unreliable (a virtual machine, no isolated core, a frequency
governor other than `performance`, a busy sibling hyperthread), then runs the latency set,
the counters, the sweeps, the ITCH replay and the pipeline, pinned. It has been run only
under WSL with small sizes, to check that its steps work. It has not been run on bare metal,
and no number in this file comes from it.

## Reproducing

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOB_NATIVE=ON && cmake --build build -j

bash scripts/run_bench.sh ./build/bench/ob_bench data      # PIN=4 to pin every run
./build/bench/ob_bench --replay-out=data/replay.json --replay-ops=2600 --seed=42

python3 scripts/plot.py data/*_s*.csv --outdir docs/figures
python3 scripts/sweep_depth.py --bench ./build/bench/ob_bench
python3 scripts/sweep_capacity.py --bench ./build/bench/ob_bench
python3 scripts/build_dashboard.py

./build/tools/itch_synth --out=day.itch --orders=2000000 --seed=7
./build/tools/itch_replay --symbol=OBSYN --pin=4 day.itch
./build/tools/ob_pipeline --orders=1000000 --cpus=2,4,6
```

`plot.py` writes `latency_percentiles.{csv,md,png}`, `latency_speedup.{csv,md}`,
`latency_tail.png` and `dashboard_data.json`. The sweeps write `latency_vs_depth.*` and
`latency_vs_capacity.*`. The tables in this file are those `.md` files pasted in.
`build_dashboard.py` writes `docs/dashboard.html` from the same data plus the replay
recording.

The raw CSVs are about 40 MB per run. Write them somewhere that is not synced or scanned while
the benchmark runs: this repository sat in a OneDrive folder, and the sync client used two to
three cores for minutes after each batch of files landed.

The replay recording is a separate demonstration mix (a narrow band, more order types, a few
deliberate rejects). It is not timed and is not the benchmark workload.

## Threats to validity

- **A laptop in use, not an isolated machine.** One performance core is pinned but not
  isolated, frequency scaling and turbo are on, and other programs were using about a
  quarter of the machine during this run. p50 is repeatable across seeds to within the
  ranges shown. p99 and beyond partly measure the machine: the maxima are scheduler and
  interrupt events, not the books.
- **The baseline's result depends on the platform, most likely on the allocator.**
  `MapBook` allocates on every resting add. On Windows with the UCRT heap that add has a
  median of 376 ns; under WSL2 with glibc it is 273 ns, and the engine's lead on that row
  drops from 1.60× to 1.13×. The two builds also differ in compiler version and
  optimisation level (g++ 13.3 at `-O3` against g++ 16.2 at `-O2`), so the allocator's
  share was not isolated; the engine's own medians, which involve no allocation, moved by
  less than 20 ns. The baseline was not tuned, and it was not made slow on purpose.
- **Capacity is a free parameter, and the headline setting is not the engine's best.** Both
  books are given room for 65,536 orders while about 200 rest. The capacity sweep
  shows what that costs `FastBook` on adds, and that a setting near the live book would
  flatter it instead. Neither extreme is the truth; a real deployment sizes for the worst
  day.
- **Sequential order ids favour the baseline.** libstdc++ hashes an integer to itself, so
  consecutive ids land in consecutive buckets. `FastBook` scrambles ids and gives that
  locality up. Exchange order references are close to sequential, so this is the realistic
  case, but scattered ids would move the two books in opposite directions and that run has
  not been done.
- **The timer is inside every sample.** An empty timed region costs about 35 ns
  and that is included in every figure. It is the same for every book, so differences in
  nanoseconds are unaffected, but ratios are pulled toward 1. It is not subtracted because
  the cost measured around nothing is not guaranteed to be the cost around an engine call.
- **The timer changed in December 2026, so older numbers are not comparable.** Until then a
  timed region was a bare `rdtsc` at each edge, which counted some harness work as cancel
  time and let adds finish their last cache miss after the closing timestamp. Any figure
  from before this change (the optimisation history above) carries that error.
- **Closed loop.** In the latency benchmark each operation starts when the previous one
  returns. These are service times; there is no arrival process. Only the pipeline's paced
  runs measure waiting.
- **Mostly synthetic flow.** The latency benchmark's generator is a model: one instrument,
  a small stationary book. The only timing on real order flow is the AAPL replay: one
  symbol, one day, and a stream of calls reconstructed from the exchange's output.
- **The Linux numbers are from WSL2.** That is a virtual machine: pinning fixes the virtual
  CPU, not the physical core underneath it, and the hypervisor can move it to an efficiency
  core. They show what changes with the compiler, the optimisation level, the C library and
  the allocator together. They are not bare-metal numbers.
- **No hardware counters.** Every explanation that mentions a cache is an inference from
  timings and from the capacity sweep, not a measured miss count.
- **The sweeps use one seed.** The headline table has five seeds and a range; the depth and
  capacity tables have one run per cell.
