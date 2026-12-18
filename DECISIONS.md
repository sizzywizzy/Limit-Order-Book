# Design decisions

Every non-obvious choice in this codebase, with the alternative that was rejected and why.

**Rule: write the entry before writing the code.** If the justification cannot be articulated,
the implementation is not ready to be written. This file doubles as interview preparation —
every entry here is a question someone will ask.

Format for each entry:

> **Decision.** What was chosen.
> **Alternatives.** What else was considered.
> **Reasoning.** Why this one won.
> **Consequences.** What this makes easy, and what it makes hard or impossible.

---

## 001 — Prices are integers, not floating point

**Decision.** `Price` is `std::int64_t`, measured in ticks from a documented base.

**Alternatives.** `double`; a fixed-point wrapper class; `std::decimal`.

**Reasoning.** Prices are inherently discrete — instruments trade in ticks, not on a continuum.
Price equality comparison happens on essentially every operation, and floating point makes
equality ambiguous: two prices that should be identical can differ in the last bit after
arithmetic. An integer comparison is also a single instruction, where a float comparison plus
epsilon tolerance is several.

**Consequences.** Conversion to and from display prices happens at the boundary and must be
done in exactly one place. The tick size becomes an explicit, documented parameter rather than
an implicit assumption. Arithmetic on prices cannot silently lose precision.

---

## 002 — Two engines, one interface

**Decision.** A reference engine and an optimised engine are both maintained permanently behind
the same public interface, emitting the same event stream.

**Alternatives.** Build the optimised engine directly; build the naive one and delete it after.

**Reasoning.** The reference engine serves two roles that nothing else can. It is the
**correctness oracle** for differential testing — the only way to make a defensible claim that
the optimised engine is right across input space rather than just on hand-written cases. And it
is the **performance baseline** — speedup claims are meaningless without a stated, honest
comparison point, and a deliberately slow baseline is a form of cheating.

**Consequences.** Every feature must be implemented twice. This is real cost, and it is
accepted deliberately: it buys a validation strategy that no amount of unit testing replaces.

**Later change (011).** The performance-baseline role described above moved to `MapBook`.
After 010 the reference engine looks ids up by linear scan, which made it exactly the
deliberately slow baseline this entry warns against. It remains the correctness oracle.
As of the current tree, the differential layer has held both engines value-identical over
1,000,000+ randomised operations per run.

---

## 003 — Price levels in a flat array, best prices in a tiered bitmap

**Decision.** Each side's levels live in one contiguous `std::vector<Level>` indexed by tick
offset from a base price, so level lookup is one add and one array index. Which levels are
occupied is tracked in a three-tier occupancy bitmap (one bit per tick, one summary bit per
64-bit leaf word, one top word over the summaries — up to 64³ = 262,144 ticks). Best bid is
"highest set bit", best ask is "lowest set bit": at most three find-first-set instructions and
three loads, with no incremental cursor state to keep coherent.

**Alternatives.**
- `std::map<Price, Level>` — the classic. O(log P), a red-black node allocation per level, and
  every lookup is a pointer chase through nodes scattered across the heap.
- A min-max heap (or `std::priority_queue` pair) over active prices — O(1) peek at the best,
  but O(log P) insert and delete, and critically **no O(1) removal of an arbitrary level**:
  when a cancel empties a level that is not the best, a heap needs an auxiliary index plus a
  sift to fix up, and its comparison chain is a run of unpredictable branches.
- Flat array with incrementally maintained `best_bid`/`best_ask` cursors and a linear walk to
  the next occupied level when the best empties — simple, and usually fine, but the walk is
  O(gap) with a worst case of the whole band, and "usually fine" is exactly the kind of tail
  the percentile reporting exists to expose.

**Reasoning.** The book does three price-structure operations constantly: find a level by
price, find the best level, and activate/deactivate a level. The array makes the first O(1).
The bitmap makes the other two O(1) — not amortised, not expected — with word operations on a
structure small enough to stay resident (a 16,384-tick side is 2 KiB of leaf bits plus 40 bytes
of summaries). Branches are near-absent; `countl_zero`/`countr_zero` compile to single
instructions. Against the map this removes allocation and pointer chasing; against the heap it
removes the log factor, the sift-up branches, and the arbitrary-deletion problem, because
clearing any bit costs the same as clearing the best one.

**Consequences.** The price range is bounded: orders outside `[base, base + num_ticks)` are
rejected explicitly, and the band is a construction parameter documented per instrument. Memory
is O(num_ticks) per side regardless of occupancy (24 bytes per level slot), which is the price
of O(1) indexing and is a few hundred KiB for realistic bands. The 64³ tier cap is asserted at
construction; a wider band needs a fourth tier, which is a mechanical extension.

---

## 004 — Intrusive FIFO with 32-bit slot indices, not pointers

**Decision.** The `prev`/`next` links of each level's FIFO live inside `FastOrder` itself, as
`std::uint32_t` indices into the order pool, with `npos32` as the null. Unlinking is four
writes given a slot index. `Level` stores only `{head, tail}` plus its aggregates.

**Alternatives.** `std::list<Order>` per level (a node allocation per order, cancel needs a
stored iterator); intrusive links as raw `Order*` pointers (the classic HFT layout, and what
the build manual sketches); `boost::intrusive::list`.

**Reasoning.** Intrusive-ness is the non-negotiable part: it is what makes cancel O(1) with no
search and no deallocation, and cancel volume is why this project exists. Indices rather than
pointers is the refinement: they are half the size (8 bytes of links per order instead of
16), they stay valid under anything that moves the pool's storage, they serialise trivially,
and the pool's free list can reuse the same `next` field with no casting games. The index
arithmetic (`pool[i]`) costs one add against a base register that the optimiser keeps hot.

**Consequences.** Order lifetime is manual: a slot's contents are dead the instant it returns
to the pool, and nothing enforces that except discipline and the ordering rule in 007/3.5 —
which is precisely what the sanitised differential run exists to check mechanically. A book is
limited to 2³²−2 concurrent orders, which is not a real limit for a per-instrument book.

**Later change.** `FastOrder` no longer stores its price, which is `base + tick`. That took
the slot from 40 bytes to 32, two per cache line, and a `static_assert` holds it there
(RESULTS.md, optimisation history). With pointer links the same fields would need 40 bytes.
The owner added by 013 went into what was padding.

---

## 005 — Fixed-capacity pool; exhaustion rejects; free list through `next`

**Decision.** `SlotPool<FastOrder>` is sized once at construction, value-initialised (which
pre-faults every page), and threads its free list through the `next` link the order already
carries. A limit order that would need a slot when `in_use == capacity` is rejected up front
with `CapacityExhausted`, before any matching. IOC, FOK and market orders are exempt — they
never rest, so they still match against a full book.

**Alternatives.** Grow on exhaustion (amortised allocation); abort on exhaustion; reject only
the residual after matching (fill what crosses, then drop what would have rested).

**Reasoning.** Growth reintroduces allocation on exactly the path the pool exists to clean, and
does it at the worst possible moment — peak load. Aborting turns an operational condition into
an outage. Rejecting the residual after matching was the closest call: it is more permissive,
but it makes acceptance depend on fill outcome, so the same order in the same book state either
trades-then-vanishes or rests depending on quantity arithmetic — a semantics that is harder to
state, harder to test, and surprising to a client. Up-front rejection keeps "accepted" meaning
one thing, and a full book is an operational fault that should be loud. The free-list reuse
costs zero extra bytes per slot; value-initialisation makes first-touch page faults a
construction cost instead of a first-thousand-operations cost.

**Consequences.** Capacity is a per-book configuration decision that must be sized to the
instrument (it is also what bounds the id index's load factor, see 007). A fully-booked venue
refuses new passive interest rather than degrading — the failure mode is visible in the event
stream as explicit rejections.

---

## 006 — Modify: reduce in place, otherwise cancel-replace

**Decision.** `modify(id, new_price, new_qty)` with the same price and `new_qty ≤` current
updates in place and **keeps queue position**, emitting `Reduced`. A price change or a quantity
increase is executed as cancel + fresh submit of a limit order with the same id — it re-enters
the pipeline (it may trade immediately, rest at the tail, or be rejected by the band check) and
**loses queue position**, emitting `Cancelled` then whatever the submit produces. Modify to
quantity zero is a cancel.

**Alternatives.** Keep priority on any same-price modify (including increases); a dedicated
"replace" message with its own id pair; rejecting price changes outright.

**Reasoning.** This mirrors standard exchange behaviour (NASDAQ's Order Replace and NSE's
modification rules have the same shape): you may give up size without penalty, because that
takes nothing from anyone behind you; you may not gain size or move price while keeping the
time priority you earned under different terms — that would let a front-of-queue order be
silently rewritten into a different economic bet. Routing the replace through the ordinary
submit path means there is exactly one matching pipeline to test, and the differential layer
holds both engines to it.

**Consequences.** A modify can produce a multi-event sequence (`Cancelled`, trades, `Accepted`)
that clients must be prepared to read. A replace to an out-of-band price kills the order rather
than leaving the old one resting — defensible (a cancel-replace is two operations, and the
cancel half succeeded) and stated here deliberately.

---

## 007 — Id lookup: flat open addressing with backward-shift deletion

**Decision.** `IdIndex` maps client-assigned 64-bit ids to pool slots in one contiguous
power-of-two table, linear probing, splitmix64-finalizer hash, sized to at least twice the pool
capacity so load never exceeds 0.5. Deletion is backward-shift compaction, not tombstones.
Id 0 is reserved as the empty-cell marker and rejected at the boundary (`InvalidId`).

**Alternatives.** `std::unordered_map<OrderId, u32>` — a node allocation per insert, a pointer
chase per lookup, and bucket iteration that wanders the heap. Direct array indexing by id — the
fastest possible, but requires the engine to assign dense ids, and this book accepts client
ids, which are arbitrary. Tombstone deletion — simpler to write, but under cancel-dominated
flow the tombstone count grows monotonically between rehashes, probe chains lengthen, and the
structure needs periodic rebuilding: a latency cliff scheduled for later.

**Reasoning.** Cancel's first step is this lookup, so it sits on the hottest path in the
engine. At load ≤ 0.5 with a well-mixed hash, the expected probe run is ~1.5 cells — one cache
line — and there is no allocation, no rehash, and no degradation over time: backward-shift
leaves the table exactly as if the erased key had never been inserted. The mixing step matters:
client ids are typically sequential, and without a finalizer they would stride through the
table in runs.

**Consequences.** The table is 16 bytes × 2 × capacity of committed memory (2 MiB at 64k
orders) — bought once at construction. The ordering hazard of ARCHITECTURE.md 3.5 lives here:
erase from this index *before* releasing the slot, or a recycled slot is reachable under a dead
id. Reserving id 0 is an API restriction, documented and enforced with an explicit rejection.

---

## 008 — Events through a compile-time sink; fixed-layout comparable values

**Decision.** Engines are templates over an `EventSink` concept and emit fixed-size `Event`
values (`Accepted`, `Trade`, `Reduced`, `Cancelled`, `Rejected`) with defaulted equality. The
default sink is a no-op that vanishes under optimisation; tests use a recording sink;
`BookUpdate` is not emitted at all.

**Alternatives.** Virtual observer interface; a returned `std::vector<Event>` per call; an
internal ring buffer the caller drains; a `BookUpdate` event per aggregate change.

**Reasoning.** A virtual call per event is an indirect branch on the hot path and blocks
inlining; returning vectors allocates. The compile-time sink costs nothing when unused and
exactly the sink's own code when used, and it makes determinism testable: two engines, same
input, `operator==` over whole streams. `BookUpdate` was dropped because it is derivable — every
aggregate change is implied by an `Accepted`/`Trade`/`Reduced`/`Cancelled` already in the
stream — and emitting it would double event volume to say nothing new. The ledger in the
property harness reconstructs book state from the stream, which checks the derivability claim
after every operation.

**Consequences.** The sink type is part of the book's type (`FastBook<VectorSink>`), so
production and test instantiations are distinct types — acceptable in exchange for zero
dispatch cost. Consumers wanting level deltas compute them from the stream.

**Later change (012, 013, 014).** The stream now has seven event types. `Done` ends an
incoming order that does not rest (012), and `StateChanged` records a halt or a reopening
(014). `Cancelled` and `Done` carry an `EndReason`, and `Accepted` carries the order's owner
(013, 015). The event is still 40 bytes: the new fields went into what was padding.

---

## 009 — The instrument is a European option series, held as inert metadata

**Decision.** `OptionSeries` (underlying id, expiry, strike, call/put) is carried by the book
for identification, and `ExerciseStyle` has exactly one enumerator: `European`. The matching
core never reads any of it.

**Alternatives.** Supporting both exercise styles behind a flag; modelling the instrument
inside the engine (expiry checks, exercise messages); leaving instruments out entirely.

**Reasoning.** The scope is European options, and European exercise means nothing can happen to
the contract intraday except trading — no early exercise, no assignment risk touching resting
orders mid-session. That is why the matching core can be instrument-agnostic *by proof rather
than by hope*: there is no intraday lifecycle event to handle, so none is handled, and making
American style unrepresentable in the type turns "we don't support early exercise" from a
runtime promise into a compile-time fact. Settlement at expiry is a clearing-house process,
outside a matching engine's boundary.

**Consequences.** One book per series; a venue quoting a chain instantiates many books (they
are cheap: the arrays dominate, and construction is the only allocation). Adding American
options later is deliberately *not* a flag flip — it would add an enumerator and force every
consumer of `ExerciseStyle` to be revisited, which is the correct amount of friction for a
semantics change.

---

## 010 — The reference engine is map-free too: sorted vectors and linear scans

**Decision.** `NaiveBook` keeps each side as a `std::vector` of levels sorted by price
(`lower_bound` + `insert`/`erase`), `std::list<Order>` FIFOs, and **no id index at all** —
cancel and modify find their order by scanning the book. This makes the codebase contain no
`std::map` and no `std::unordered_map` anywhere in engine code.

**Alternatives.** The classic `std::map<Price, Level>` + `std::unordered_map<OrderId, iterator>`
reference (what the build manual sketches).

**Reasoning.** Two forces. First, the project constraint: no maps in the order book — and the
reference engine is an order book, so it honours the same constraint rather than smuggling the
banned structure in through the test fixture. Second, and independently: the oracle's one job
is to be *obviously* correct. A sorted vector inspected with `lower_bound` is a transparent
model of "levels in price order"; a linear scan is a transparent model of "the order with this
id, wherever it is" — it cannot have a stale-index bug, because there is no index to go stale.
The oracle got simpler, not just compliant. O(P) level insertion and O(N) cancel are fine in a
component whose job description is trust, not speed — and it still gives the benchmark a
baseline whose constant factors resemble the map version's story (node-per-order allocation,
pointer-chasing FIFOs).

**Consequences.** Differential runs are bounded by the naive engine's O(N) scans, so their op
counts are chosen with the oracle's speed in mind (1M ops ≈ tens of seconds at test
capacities). The oracle is far slower per cancel than a `std::map` book, so it is not a valid
performance baseline: it is used for correctness only, and speedups are measured against the
`std::map` book of 011.

---

## 011 — The performance baseline is a conventional `std::map` book, kept outside the engine

**Decision.** Speedups are reported against `MapBook` (`baseline/book_map.hpp`): one
`std::map<Price, Level>` per side, a `std::list<Order>` per level, and a
`std::unordered_map<OrderId, locator>` so cancel is O(1) expected. It uses the default
allocator and reserves the id map to capacity at construction. It implements the same
interface and event semantics as the two engines and runs under the same unit, property and
differential layers. `NaiveBook` stays as the correctness oracle and is no longer the baseline
for any performance figure.

**Alternatives.** Keep `NaiveBook` as the baseline (010). Compare against a third-party
engine. Report absolute numbers with no baseline.

**Reasoning.** `NaiveBook` finds an order by scanning the book. No real engine does that, so a
ratio against it measures the absence of an index and grows without bound as the book grows.
The `std::map` book is the design that 003–007 replace, so comparing against it isolates what
those choices buy: no allocation, no pointer chasing, no tree walk. The id map is reserved up
front and the locator stores both iterators, because a baseline that rehashes mid-run or
re-walks the tree on cancel would be slower than what a competent first version does. A
third-party engine would differ in semantics and event output, so the two could not be driven
with an identical stream or checked against each other.

It lives in `baseline/`, outside `include/ob/`: the no-map constraint of 010 is about the
engines, and the baseline has to use the structures the engine avoids.

**Consequences.** Three implementations must stay event-identical; the differential layer
checks `MapBook` against `FastBook` the same way it checks `NaiveBook`. The baseline's cost is
mostly allocator calls, so the measured ratio depends on the platform allocator, and
RESULTS.md names it. Against the map the gap is a constant factor, not a difference in
complexity class: both cancel in O(1), and the depth sweep shows that.

---

## 012 — Every submit ends with exactly one of `Accepted`, `Done` or `Rejected`

**Decision.** An incoming order that does not come to rest emits a `Done` event after its
trades. `Done` carries the order id, its side, the limit price as submitted, the quantity
discarded unfilled (zero when the order filled completely) and an `EndReason`: `Filled`,
`Expired` (an IOC or market remainder, which cannot rest) or `SelfTrade` (013). An order that
rests still ends its submit with `Accepted`, and a refused one with `Rejected`. Resting orders
get no `Done`: a resting order ends with a `Cancelled` or with the `Trade` that takes its
remaining quantity to zero. `Cancelled` carries an `EndReason` too (`Requested` or
`SelfTrade`).

**Alternatives.** Leave the ending implicit, as before. Emit `Done` for makers as well. Put a
"last fill" flag on `Trade`.

**Reasoning.** Before this a fully filled IOC ended with its last `Trade`, and a market order
into an empty side produced no event at all. A client could not tell "finished" from "still
working" without knowing the order type and summing fills, and could not tell an order that
found no liquidity from a message that was lost. One terminal event per submit makes the
stream describe itself, and it gives conservation a per-order form: quantity submitted equals
quantity traded plus quantity rested or discarded. Makers are left alone because their
remaining quantity is already carried by `Accepted`, `Reduced` and `Trade`, and a second event
per fill would double the most frequent event.

**Consequences.** One more event per aggressive order. The event stream changes, so stream
checksums and replay recordings from before this entry no longer match.

---

## 013 — Self-trade prevention: an owner on the order, checked at match time

**Decision.** `submit` takes an `OwnerId` (16 bits; 0 means no owner and is never prevented).
When the next maker in priority has the taker's non-zero owner, the book applies its
`StpPolicy`:

- `CancelNewest` (the default): the taker stops. Fills already made stand, the remainder is
  discarded with `Done{SelfTrade}`, and it does not rest even if it is a limit order.
- `CancelOldest`: the resting order is removed with `Cancelled{SelfTrade}` and matching
  continues.

A fill-or-kill order with an owner is feasible only if the policy would let it fill
completely. The policy is configuration of the book, not part of an order.

**Alternatives.** No prevention (the earlier scope). A policy per order. Decrement both
orders. Cancel both. Skip the own order and trade with the next one.

**Reasoning.** Whether two orders of one owner would trade depends on the book at the moment
of the match, so the check belongs in the match loop and not at entry. Skipping the own order
is the one option that is wrong rather than merely different: it lets an order further back
in the queue trade first, which breaks time priority for everyone behind it. The two policies
kept are the ones that need no arithmetic beyond what matching already does. A per-order
policy is closer to what venues offer, and would add a parameter to every submit for a choice
that is in practice made once per account. The owner fits in padding `FastOrder` already had,
so the slot stays at 32 bytes.

**Consequences.** One comparison per maker in the match loop. A fill-or-kill order with an
owner walks orders, not level aggregates, on its feasibility pass: O(orders walked) for that
one case. `Accepted` carries the owner, because a rebuilt book (015) needs it.

---

## 014 — Trading state: `Open` or `Halted`

**Decision.** `set_state()` switches the book between `Open` and `Halted`; a change emits
`StateChanged`. While halted every `submit` is rejected with `Halted`. `cancel` works. `modify`
works when it only reduces or cancels; a modify that would re-enter the order (a price change
or an increase) is rejected with `Halted` and the order stays where it is. A book starts
`Open`.

**Alternatives.** Accept orders during a halt without matching them and uncross with an
auction on reopening, which is what equity venues do. Freeze everything, cancels included.

**Reasoning.** Letting participants take orders out but not put them in is the smallest
behaviour that is useful, and it keeps the book uncrossed at all times. Accepting orders
without matching leaves a crossed book that only a call auction can resolve: a second matching
algorithm (one clearing price, maximum volume, its own tie-breaks), which is not built.
Freezing cancels would hold participants to risk they are asking to remove.

**Consequences.** One branch at the top of `submit`. The state is in the event stream, so a
rebuilt book (015) is halted if the original was. There is no opening or halt auction; that
is listed under open questions.

---

## 015 — A book can be rebuilt from its own event stream

**Decision.** `FastBook::replay(event)` applies one recorded event without matching and
without emitting anything, and `ob::rebuild(book, log)` feeds it a whole log. The rebuilt book
equals the original in levels, orders, owners, queue order and trading state. Each event is
checked against the current state, and the first one that does not fit stops the rebuild and
is reported by index.

**Alternatives.** Recover by replaying the inputs through the matcher, which already works
because the engine is deterministic. Snapshot plus deltas.

**Reasoning.** 008 claims the event stream is complete; until now only a test relied on that.
Rebuilding from outputs does not run the matching code, so it is what a consumer that never
sees the inputs can do (a market-data process, a warm standby), and a log written by one
version of the matcher can be loaded by another. Queue order is recoverable because `Accepted`
events appear in arrival order, an in-place reduce keeps its position, and every other change
of position is a `Cancelled` followed by a new `Accepted`. Only `FastBook` has `replay`; the
oracle and the baseline are test instruments and do not need recovery.

**Consequences.** `Accepted` had to carry the owner. The log grows without bound, and
truncating it with a snapshot is still open. The self-trade policy is configuration and is
not in the log.

---

## 016 — Real data: replay NASDAQ ITCH and check each execution against the book

**Decision.** `feed/itch.hpp` decodes TotalView-ITCH 5.0 in the length-prefixed file format,
and `feed/itch_replay.hpp` applies one symbol's messages to a book. ITCH is the exchange's
output, not its input: it says which resting order was executed, never what the incoming
order was. So for each `E` (order executed) message the replay first asks the book whether
that order is first in line at the best price. If it is, the replay sends an opposite-side
IOC for the executed quantity and requires the engine to report exactly that fill. If it is
not, the message is counted as a divergence and the exchange's outcome is applied as a
reduction, so the book stays in step with the exchange either way.

**Alternatives.** Rebuild the book from ITCH without running the matcher (a pure book
builder; it checks nothing about matching). Reconstruct the incoming orders from execution
bursts and replay those (the taker's limit price and type are not in the feed, so this
means guessing). Use an order-entry log instead (not public).

**Reasoning.** The claim worth checking is price-time priority on flow that no generator of
mine produced: across a full day, does the exchange execute the order this book has at the
front? That needs only the feed. Sending the fill through `submit` rather than applying it
by hand keeps the matcher in the path, so the replay also yields a command stream that any
of the three books can run, which gives a FastBook against `std::map` timing on real flow.

**Consequences.** Some of the feed is outside what a continuous book can reproduce, and the
replay counts these rather than hiding them: executions at a price other than the display
price (`C`, mostly auction crosses), orders that would cross the book when added (possible
during a halt's quotation period; they are parked outside the book), prices that are not a
whole number of ticks or are outside the band, and trades of non-displayed orders (`P`,
which never touch the book). An `H` trading action does not set the book to `Halted`:
NASDAQ accepts orders during a quotation period and 014's halt does not. One symbol per
run. The reader stops at the first malformed frame and reports its offset instead of
applying part of a corrupt file. The feed code is outside `include/ob/` and may use
standard containers; the engine is unchanged apart from the `front_order` query.

**Result.** Run on NASDAQ's sample day of 30 December 2019 for six symbols (RESULTS.md):
of 215,650 executions of displayed orders, 98.89% were of the order this book had first in
line and none was away from the best price. In all 2,400 exceptions the executed order had
the lowest reference number at its price, so the feed's order of arrival, not the
matching, is what differed. The replay queues orders in feed order because that is all a
feed handler sees; a book ranked by reference number would be a different decision and
has not been made.

---

## 017 — Threads: read, match and publish stages joined by single-producer rings

**Decision.** `include/ob/spsc_ring.hpp` is a bounded single-producer single-consumer ring:
power-of-two capacity, head and tail on separate cache lines, each side keeping a cached
copy of the other's index, no locks and no allocation after construction.
`tools/ob_pipeline` runs three threads joined by two rings. The reader stamps and forwards
commands, the matcher owns the book and is the only thread that touches it, and the
publisher consumes events. A full ring makes the producer wait (back-pressure), so nothing
is dropped. The tool reports the time a message spends crossing each ring and compares it
with the same work done on one thread.

**Alternatives.** Mutex and condition variable (a syscall per hand-off when contended).
A multi-producer queue (pays for atomics on a path with exactly one writer). One thread
doing everything (the baseline being compared against, and it stops scaling once parsing
or publishing costs as much as matching). Dropping when full (wrong for an order stream).

**Reasoning.** Matching is sequential by definition, so the book stays single-threaded
(002, 008); what can move to other threads is the work on either side of it. That only
pays if the hand-off is cheaper than the work moved, so the hand-off is what gets measured.
With one writer and one reader, an index store with release ordering and a load with
acquire ordering is enough, and the cached index means the common case touches no line the
other thread is writing.

**Consequences.** The threads busy-wait, so each needs its own core, and on a machine with
fewer free cores than threads the numbers mean little. Latency under load includes time
spent queued, which is why the tool can pace its input (`--rate`) as well as run flat out.
The ring is run under ThreadSanitizer in CI. That is the only test that sees a missing
release or acquire: with every ordering weakened to relaxed, the two-thread test still
gets the right answer on x86 and ThreadSanitizer reports a data race.

---

## Rejected ideas

Things considered and deliberately not done. Keeping this list is as useful as the decisions
themselves — it shows the design space was explored rather than stumbled into.

| Idea | Why not |
|---|---|
| Lock-free multi-writer book | Out of scope; single-writer is the realistic model for a matching engine core — sequencing *is* the product (ARCHITECTURE.md 6) |
| Min-max heap over active price levels | O(log P) with branchy sifts and no O(1) arbitrary-level deletion; the tiered bitmap does the same job in O(1) word ops (see 003) |
| `std::pmr` arenas instead of the slot pool | Still allocator-shaped: per-object headers, type erasure through `memory_resource`, and no free-list-through-`next` trick; the pool is smaller and simpler |
| Pointer-based intrusive links | Twice the link footprint of 32-bit indices for no capability the book uses (see 004) |
| Tombstone deletion in the id index | Probe chains grow monotonically under cancel-heavy flow — a scheduled latency cliff (see 007) |
| Per-order `shared_ptr`/`unique_ptr` ownership | Ownership is already exactly the pool's; smart pointers would add control blocks and destructor plumbing to a structure whose lifetime discipline is the design |
| `BookUpdate` events | Derivable from the rest of the stream; doubling event volume to restate it buys nothing (see 008) |
| Skipping an own order during matching | It would let an order further back trade first; self-trade prevention cancels one side instead (see 013) |
| Accepting orders during a halt | Leaves a crossed book that needs a call auction to resolve; a halt rejects entry and allows exit (see 014) |

---

## Open questions

Things not yet resolved. Move them into a numbered decision once settled.

- [ ] Opening and halt auctions: accept orders while halted and uncross at one price on
      reopening (014 rejects entry instead).
- [ ] Truncating the event log with a snapshot so a rebuild (015) does not start from the
      first event.
- [ ] Snapshot delivery for late joiners: the L2 `snapshot()` query exists, but a replayable
      snapshot+delta protocol (sequence numbers in events) is unspecified.
- [ ] Whether the bitmap should grow a fourth tier (→ 16.7M ticks) or stay capped with the
      band a hard product constraint.
