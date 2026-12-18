# Architecture

Detailed design of the matching engine. For *why* each choice was made, see
[DECISIONS.md](DECISIONS.md); this document describes *what* the system is.

---

## 1. Domain model

### The instrument

Each book trades exactly one **European option series** (`ob::OptionSeries`: underlying id,
expiry, strike, call/put). European exercise means nothing happens to the contract intraday
except trading, so the matching core carries the series as inert metadata and never reads it —
there are no exercise or assignment message paths to have bugs in. `ExerciseStyle` has exactly
one enumerator, so an American series is unrepresentable rather than unhandled
(DECISIONS.md 009). The book's price axis is the option *premium*, in ticks.

### The book

A limit order book holds resting orders on two sides. Bids are sorted descending by price, asks
ascending — so the "best" price on each side is the one an incoming order on the opposite side
meets first.

**Invariant.** At rest, `best_bid < best_ask` whenever both sides are non-empty. The book never
crosses. If an incoming order would cross, it matches immediately instead of resting; whatever
quantity remains unfilled rests at its limit price.

### Price-time priority

Two orders compete on two keys, in this order:

1. **Price.** A better price matches first — higher for bids, lower for asks.
2. **Time.** Among orders at the same price, the earliest arrival matches first.

This is why each price level is a **FIFO queue**, not a set or a heap. Position in that queue is
economically meaningful: being early means being filled first, which is sometimes valuable and
sometimes adverse.

### Order lifecycle

```
                    ┌─────────────┐
     add ─────────▶ │  crossing?  │
                    └──┬───────┬──┘
                   yes │       │ no
                       ▼       ▼
                  ┌────────┐  ┌────────┐
                  │ match  │  │  rest  │
                  └───┬────┘  └───┬────┘
                      │           │
            ┌─────────┴───┐       │
            ▼             ▼       ▼
        ┌────────┐  ┌──────────────────┐
        │ filled │  │  resting (in a   │
        └────────┘  │  level's FIFO)   │
                    └───┬─────────┬────┘
                        │         │
                 cancel │         │ matched by
                        ▼         ▼ an aggressor
                   ┌─────────┐ ┌────────┐
                   │cancelled│ │ filled │
                   └─────────┘ └────────┘
```

---

## 2. Types

| Type | Underlying | Notes |
|---|---|---|
| `Price` | `std::int64_t` | Ticks from a documented base. Never floating point. |
| `Quantity` | `std::uint64_t` | In lots. One lot is the instrument's minimum tradeable unit; never fractional. |
| `OrderId` | `std::uint64_t` | Client-assigned. **0 is reserved** (empty marker in the id index) and rejected. Uniqueness among live orders is enforced with a `DuplicateId` rejection. |
| `Side` | `enum class : uint8_t` | `Buy`, `Sell`. |
| `OrderType` | `enum class : uint8_t` | `Limit`, `Market`, `IOC`, `FOK`. |
| `OwnerId` | `std::uint16_t` | Who an order belongs to, for self-trade prevention. 0 means no owner. |
| `TradingState` | `enum class : uint8_t` | `Open`, `Halted`. |
| `StpPolicy` | `enum class : uint8_t` | `CancelNewest` (default), `CancelOldest`. |
| `OptionSeries` | struct | Underlying id, expiry (YYYYMMDD), strike, `OptionRight`, `ExerciseStyle::European`. |
| `LevelView` | struct | One row of a level-2 snapshot: price, aggregate qty, order count. |
| `Event` | struct | Fixed-layout value with defaulted `==`; see section 5. |
| `npos32` | `std::uint32_t` | "No slot" sentinel for all index-linked structures. |

All three books (`FastBook`, `NaiveBook` and the `std::map` baseline `MapBook`) share one
public interface (identical signatures, identical event semantics):

```cpp
Book(base_price, num_ticks, capacity);            // + overload taking OptionSeries
Book(series, base_price, num_ticks, capacity);

void submit(id, side, type, price, qty, owner = 0);             // owner: section 4.1
void cancel(id);
void modify(id, new_price, new_qty);

void         set_state(TradingState);                           // section 4.4
TradingState state();
void         set_stp_policy(StpPolicy);                         // section 4.1
StpPolicy    stp_policy();

std::optional<Price>    best_bid() / best_ask();
Quantity                quantity_at(side, price);
std::optional<Quantity> open_quantity(id);
std::size_t             order_count();
std::optional<OrderId>  front_order(side);                      // head of the best-price queue
std::size_t             snapshot(side, std::span<LevelView>);   // best-first
const char*             validate();                             // nullptr = invariants hold

const OptionSeries&     instrument();
Price                   base_price();
std::size_t             num_ticks() / capacity();
Sink&                   sink();
```

`FastBook` has one call the other two do not: `replay(event)`, which applies one recorded
event so that a book can be rebuilt from its log (section 4.5).

The books are class templates over an **event sink** (`FastBook<Sink>`, `NaiveBook<Sink>`,
`obbaseline::MapBook<Sink>`); `NullSink` (default) compiles to nothing, `VectorSink` records
for tests (DECISIONS.md 008).

---

## 3. Components

### 3.1 Level

One price point. Holds the FIFO of orders resting at that price plus a cached aggregate
quantity and order count.

The cached aggregate must be updated on **every** quantity change including partial fills and
in-place reductions, not just on add and remove. Drift here is a classic bug and is exactly
what the property-test invariant "cached aggregate equals sum of orders" is there to catch.

Empty levels must be deactivated. A level left active with zero orders will be found by a
best-price query and produce a wrong top of book — in the fast engine "active" *is* the
occupancy bit, so deactivation is `clear(tick)`.

### 3.2 Level container

**Reference engine.** One sorted `std::vector<NaiveLevel>` per side, searched with
`lower_bound`, spliced with `insert`/`erase`. O(P) worst-case maintenance, transparently
correct, no map (DECISIONS.md 010).

**Optimised engine.** A flat `std::vector<Level>` per side indexed by tick offset from the base
price — O(1) lookup, contiguous memory, no allocation — plus a **three-tier occupancy bitmap**
per side (`ob::TieredBitmap`): one bit per tick, one summary bit per leaf word, one top word.
Best bid = highest set bit, best ask = lowest set bit, next occupied level in either direction
= masked word scan; every query is at most three find-first-set instructions and three loads
(DECISIONS.md 003). Capacity: up to 64³ = 262,144 ticks per band.

The array imposes a bounded price range. Orders outside `[base, base + num_ticks)` are rejected
with `PriceOutOfRange`; this bound is a documented construction parameter, not an implicit
assumption.

### 3.3 Order storage

**Reference engine.** `std::list<Order>` owns its orders; each insertion allocates.

**Optimised engine.** A pre-allocated `SlotPool<FastOrder>` sized at construction, with a free
list threaded through the unused slots. `acquire()` pops the head, `release()` pushes onto it —
both O(1), neither allocates. Value-initialisation at construction touches every page, so the
pool is pre-faulted before the first order arrives.

```cpp
template <FreeListNode T>          // requires a std::uint32_t `next`
class SlotPool {
    std::vector<T> slots_;         // sized once, never resized
    std::uint32_t free_head_;
public:
    explicit SlotPool(std::size_t capacity);
    std::uint32_t acquire();       // npos32 when exhausted
    void          release(std::uint32_t);
    T&            operator[](std::uint32_t);
};
```

The free list reuses the `next` link already present in `FastOrder`, so it costs no additional
memory per slot. Exhaustion rejects new limit orders up front (`CapacityExhausted`) rather than
growing; IOC/FOK/market orders never need a slot and still match against a full book
(DECISIONS.md 005).

### 3.4 Intrusive FIFO

The links live **inside** `FastOrder`, as 32-bit slot indices rather than pointers
(DECISIONS.md 004):

```cpp
struct FastOrder {                 // 32 bytes: two per cache line
    OrderId       id;
    Quantity      qty;             // remaining
    std::uint32_t prev, next;      // intrusive links; `next` doubles as free list
    std::uint32_t tick;            // owning level; the price is base + tick
    Side          side;
    std::uint8_t  pad_;
    OwnerId       owner;           // self-trade prevention (DECISIONS.md 013)
};
```

There is no stored price. A resting order's price is `base + tick`, so a `price` field would
repeat what `tick` already says; dropping it took the slot from 40 bytes to 32 (RESULTS.md,
optimisation history). A `static_assert` holds the size at 32.

Given a slot index, unlinking (`IndexFifo::unlink`) is four writes plus the level bookkeeping:

```
fifo.unlink(pool, i)               // 4 link writes, no search
level.agg   -= o.qty
level.count -= 1
if level.count == 0: bitmap.clear(o.tick)
index.erase(o.id)                  // BEFORE release — see 3.5
pool.release(i)
```

No search, no lookup, no deallocation. This is the entire justification for the structure: it
makes the most frequent operation the cheapest one.

### 3.5 Id index

Maps `OrderId → pool slot` so cancel and modify find their target in O(1).

**Reference engine.** Deliberately none: a linear scan of both sides *is* the specification of
what a lookup must return, and cannot have a stale-entry bug.

**Optimised engine.** `ob::IdIndex`: one flat power-of-two array, linear probing, splitmix64
finalizer hash, sized ≥ 2× pool capacity so load stays ≤ 0.5 and probe runs stay ~1 cache
line. Deletion is backward-shift compaction — no tombstones, so probe chains do not grow under
cancel-heavy flow (DECISIONS.md 007). Key 0 marks empty cells, which is why id 0 is rejected
at the boundary.

**Ordering hazard.** On any removal, erase from the id index *before* returning the slot to the
pool. The reverse order leaves a live index entry pointing at a recyclable slot — a
use-after-free that typically only manifests under load. This is the specific bug the sanitised
differential CI job exists to catch.

### 3.6 How the pieces fit

All three books satisfy one interface and emit the same events. `FastBook` owns four structures;
`Level` holds only a head/tail pair, the FIFO's links live inside `FastOrder` in the pool, and
the bitmap answers "best price" with no tree and no cursor to keep in step. `MapBook` is the
baseline in `baseline/book_map.hpp`, outside the engine: its `Levels` is a `std::map` from
price to level and its `Index` is a `std::unordered_map` from id to the order's position
(DECISIONS.md 011).

```mermaid
classDiagram
    direction LR

    class Book~Sink~ {
        <<interface>>
        +submit(id, side, type, price, qty, owner)
        +cancel(id)
        +modify(id, new_price, new_qty)
        +set_state(state)
        +set_stp_policy(policy)
        +best_bid() Price
        +best_ask() Price
        +quantity_at(side, price) Quantity
        +front_order(side) OrderId
        +snapshot(side, out) size_t
        +validate() error
    }

    class FastBook~Sink~ {
        -Price base_
        -size_t num_ticks_
        -OptionSeries series_
        -TradingState state_
        -StpPolicy stp_
        +replay(event) bool
        -match(taker, side, limit, qty, owner) Matched
        -place(id, side, price, qty, owner)
        -remove_resting(slot)
    }

    class NaiveBook~Sink~ {
        -vector~NaiveLevel~ sides_
        -locate(id) Loc
        -match(taker, side, limit, qty, owner) Matched
        -rest(id, side, price, qty, owner)
    }

    class MapBook~Sink~ {
        <<baseline>>
        -Levels sides_
        -Index index_
        -match(taker, side, limit, qty, owner) Matched
        -rest(id, side, price, qty, owner)
        -remove(found)
    }

    class TieredBitmap {
        -vector~uint64~ l0_
        -vector~uint64~ l1_
        -uint64 l2_
        +set(tick)
        +clear(tick)
        +first() uint32
        +last() uint32
        +next_above(tick) uint32
        +next_below(tick) uint32
    }

    class Level {
        +IndexFifo fifo
        +Quantity agg
        +uint32 count
    }

    class IndexFifo {
        +uint32 head
        +uint32 tail
        +push_back(pool, slot)
        +unlink(pool, slot)
    }

    class SlotPool~FastOrder~ {
        -vector~FastOrder~ slots_
        -uint32 free_head_
        +acquire() uint32
        +release(slot)
    }

    class FastOrder {
        +OrderId id
        +Quantity qty
        +uint32 prev
        +uint32 next
        +uint32 tick
        +Side side
        +OwnerId owner
    }

    class IdIndex {
        -vector~Cell~ table_
        +insert(id, slot)
        +find(id) uint32
        +erase(id) bool
    }

    class Event {
        +EventType type
        +Side side
        +RejectReason reason
        +EndReason end
        +OwnerId owner
        +OrderId id
        +OrderId maker_id
        +Price price
        +Quantity qty
    }

    class EventSink {
        <<concept>>
        +accepts(Event)
    }

    class OptionSeries {
        +uint32 underlying_id
        +uint32 expiry
        +Price strike
        +OptionRight right
        +ExerciseStyle style
    }

    Book~Sink~ <|.. FastBook~Sink~ : implements
    Book~Sink~ <|.. NaiveBook~Sink~ : implements
    Book~Sink~ <|.. MapBook~Sink~ : implements
    FastBook~Sink~ *-- "2 x num_ticks" Level : flat array, indexed by tick
    FastBook~Sink~ *-- "2" TieredBitmap : occupancy, O(1) best price
    FastBook~Sink~ *-- "1" SlotPool~FastOrder~ : all orders, pre-allocated
    FastBook~Sink~ *-- "1" IdIndex : id to slot, O(1)
    FastBook~Sink~ --> "1" OptionSeries : trades
    Level *-- "1" IndexFifo : price-time queue
    IndexFifo ..> FastOrder : links by u32 slot index
    SlotPool~FastOrder~ o-- "capacity" FastOrder : owns
    FastBook~Sink~ ..> Event : emits
    NaiveBook~Sink~ ..> Event : emits
    MapBook~Sink~ ..> Event : emits
    Event ..> EventSink : delivered to
```

---

## 4. Operations

### 4.1 Submit

Validation, in a fixed order shared by all three books (each failure emits `Rejected` with the
matching reason and stops): book not halted → id ≠ 0 → not a live duplicate → qty ≠ 0 → price
in band (skipped for market orders) → capacity (limit orders only) → FOK availability
pre-pass.

```
if order crosses the opposite side:
    match against levels in price order, then time order within each level
    emit a Trade event per fill (price = maker's price)
    fully consumed makers: unlink, un-index, release
    exactly emptied levels: clear the occupancy bit
    a maker with the taker's own non-zero owner: apply the self-trade policy
if quantity remains and the order type allows resting:
    acquire a slot, append to the level's FIFO tail, set the occupancy bit,
    insert into the id index, emit Accepted with the rested quantity
otherwise:
    emit Done with the unfilled quantity and the reason
```

Every submit that is not rejected ends with exactly one `Accepted` or one `Done`, so a
client always learns its order's fate from the stream (DECISIONS.md 012).

Order-type behaviour on residual quantity:

| Type | Residual after matching |
|---|---|
| Limit | Rests at its limit price (`Accepted` follows the trades); `Done{Filled}` if nothing is left |
| Market | Discarded with `Done{Expired}` (never rests; matches to the edge of the band) |
| IOC | Discarded with `Done{Expired}` |
| FOK | Impossible — availability is established *before* matching; insufficient depth rejects the whole order (`FokUnfillable`) with no partial execution |

**Self-trade prevention** (DECISIONS.md 013). An order may carry an owner (16 bits, 0 = none).
When the next maker in line has the taker's own non-zero owner, the book does not trade them:

| Policy | The maker | The taker |
|---|---|---|
| `CancelNewest` (default) | Untouched | Stops; fills so far stand; ends with `Done{SelfTrade}` and does not rest |
| `CancelOldest` | Removed with `Cancelled{SelfTrade}` | Keeps matching |

The FOK pre-pass counts only what the policy lets the order reach, so an FOK is still all or
nothing.

### 4.2 Cancel

```
look up slot by id             -> O(1)   (Rejected{UnknownOrder} if absent)
emit Cancelled with remaining
unlink from the level FIFO     -> O(1)
update level aggregate/count   -> O(1)
clear occupancy bit if empty   -> O(1)
erase from id index            -> O(1)   [must precede release]
release slot to pool           -> O(1)
```

This path has no loop and no search. That property is the design goal of the whole engine.

### 4.3 Modify

| Change | Behaviour | Queue position |
|---|---|---|
| Quantity decreased (same price) | Updated in place, `Reduced` emitted | **Preserved** |
| Quantity increased | Cancel-replace through the full submit pipeline | Lost — may trade, then rests at the tail |
| Price changed | Cancel-replace through the full submit pipeline | Lost — may trade, then rests at the tail |
| New quantity = 0 | Cancel | — |

Mirrors standard exchange behaviour: you may give up size without penalty, but you may not gain
priority you did not earn by waiting (DECISIONS.md 006).

### 4.4 Trading state

`set_state(Open | Halted)` emits `StateChanged` when the state changes (DECISIONS.md 014).

| While halted | |
|---|---|
| Submit, any type | `Rejected{Halted}`, checked before anything else |
| Cancel | Works |
| Modify, quantity down | Works, in place |
| Modify that would re-enter (price change or quantity up) | `Rejected{Halted}`; the order stays as it was |

Nothing matches while halted, because nothing can enter. There is no auction on reopening.

### 4.5 Rebuilding from the event log

`FastBook::replay(event)` applies one recorded event without matching and without emitting;
`ob::rebuild(book, log)` feeds it a whole log and returns how many events it applied
(DECISIONS.md 015). An empty book of the same geometry, given the whole stream in order,
ends up with the same levels, orders, owners, queue order and trading state. Each event is
checked against the current book first (a fill must be against the order at the front of the
best level, for example), and the first one that does not fit stops the rebuild.

---

## 5. Event output

Every operation emits a deterministic event sequence, which is what makes replay testing and
differential testing possible. Events are fixed-layout values with defaulted equality, pushed
into a compile-time sink — no virtual dispatch, no allocation (DECISIONS.md 008).

| Event | Emitted when | Payload notes |
|---|---|---|
| `Accepted` | An order (or its residual) comes to rest | qty = rested quantity; owner |
| `Trade` | A match occurs | id = taker, maker_id = maker, price = maker's price, side = taker side |
| `Reduced` | In-place quantity reduction | qty = new remaining |
| `Cancelled` | A resting order leaves without trading | qty = remaining at removal; `end` = Requested (cancel, modify-to-zero, the cancel half of a replace) or SelfTrade |
| `Done` | An incoming order finishes without resting | qty = unfilled quantity; `end` = Filled, Expired (market, IOC) or SelfTrade |
| `StateChanged` | The trading state changes | qty = the new state |
| `Rejected` | An operation is refused | `RejectReason`: InvalidId, DuplicateId, ZeroQuantity, PriceOutOfRange, CapacityExhausted, FokUnfillable, UnknownOrder, Halted |

An event is 40 bytes. `end` and `owner` occupy what was padding before they existed.

There is deliberately no `BookUpdate` event: every aggregate change is derivable from the
stream above, and the property harness checks that after every operation by reconstructing
book state from events alone.

**Determinism requirement.** The same input sequence must produce a value-identical event
stream across runs and across all three books. This is the property differential testing
checks, after every single operation.

---

## 6. Concurrency model

Single writer, single threaded. The engine performs no locking and assumes exactly one thread
mutates the book.

This is a deliberate scope decision, not an oversight: a matching engine core is conventionally
single-threaded precisely because the sequencing *is* the product — price-time priority
requires a total order over events, and concurrent mutation would destroy it.

Feeding the engine from another thread is done with a single-producer single-consumer queue
outside the engine, not with locks inside it. `include/ob/spsc_ring.hpp` is that queue, and
`tools/ob_pipeline` uses two of them (DECISIONS.md 017):

```
 bytes ─▶ reader ══ring══▶ matcher ══ring══▶ publisher ─▶ bytes
          decode           owns the book      encode, checksum
```

The ring is bounded and a full ring makes the producer wait, so the matcher's pace limits
the reader and nothing is dropped. Each index has one writer; the writer stores it with
release ordering after filling the slot and the other side loads it with acquire ordering
before reading the slot. Each side keeps a private copy of the other's index and refreshes
it only when the ring looks full or empty, so in between a push or a pop touches only its
own cache line and the slot. RESULTS.md has what the hand-off costs.

---

## 7. Market data in: the ITCH replay

`feed/itch.hpp` reads NASDAQ TotalView-ITCH 5.0 in the length-prefixed file format;
`feed/itch_replay.hpp` applies one symbol's messages to a book (DECISIONS.md 016). The feed
code is outside `include/ob/` and is not part of the engine.

ITCH reports what the exchange did, not what it was asked to do, so each message becomes a
call on the book's ordinary interface and the engine's reply is compared with the feed:

| ITCH message | Call on the book | Expected |
|---|---|---|
| `A`, `F` add order | `submit` limit | `Accepted`, no trade |
| `E` executed, and the order is first in line at the best price | `submit` IOC on the other side for the executed shares | `Trade` against that order, then `Done{Filled}` |
| `E` executed, any other order | reduce or cancel, and count a divergence | — |
| `C` executed at another price | reduce or cancel (not checkable: an auction, usually) | — |
| `X` partial cancel | `modify` down | `Reduced` |
| `D` delete | `cancel` | `Cancelled` |
| `U` replace | `cancel`, then `submit` under the new reference | back of the new queue |
| `P` hidden trade, `Q` cross | none: the displayed book is not affected | — |

An order that a continuous book cannot hold where the exchange put it (it would cross, its
price is not a whole tick, or it is outside the band) is parked: tracked by the replay and
kept off the book. At the end the book must hold exactly the orders the feed says are open.
For each execution that was not first in line the replay records the half hour it fell
in, whether either order came from a replace or was on the book before the open, and
whether the executed order has the lower reference number, which is what makes the
divergences on a real day explainable (RESULTS.md).
The calls made are recorded, so the same stream can be timed on `FastBook` and on the
`std::map` baseline.

---

## 8. Complexity summary

| Operation | `NaiveBook` (oracle) | `MapBook` (baseline) | `FastBook` |
|---|---|---|---|
| Add, passive, existing level | O(log P) find + O(1) append | O(log P) | O(1) |
| Add, passive, new level | O(P) vector splice | O(log P) | O(1) |
| Add, aggressive | O(k) | O(k) | O(k) |
| Cancel | O(N) scan | O(1) expected | O(1) expected |
| Modify, quantity down | O(N) scan | O(1) expected | O(1) expected |
| Modify, cancel-replace | O(N) + insert | O(log P) | O(1) expected |
| Best bid / ask | O(1) | O(1) | O(1), three word ops |
| Level-2 snapshot, d rows | O(d) | O(d) | O(d) |
| Allocations per operation | list and vector nodes | up to three nodes | none |

*P* = active price levels, *N* = resting orders, *k* = orders consumed by the aggressor.
Every add also checks the id for a duplicate first: O(N) in the oracle, O(1) expected in the
other two.

`MapBook` (`baseline/book_map.hpp`, DECISIONS.md 011) is the conventional `std::map` book and
is what benchmark speedups are measured against. It and `FastBook` are in the same complexity
class for cancel; the difference between them is allocation and memory layout, and RESULTS.md
measures it. `FastBook` allocates only at construction, which the property layer checks with a
counting allocator.
