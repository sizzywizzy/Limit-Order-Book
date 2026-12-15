#pragma once

// Bounded single-producer single-consumer ring. DECISIONS.md 017.
//
// One thread calls try_push, one other thread calls try_pop, and nothing
// else is allowed. Under that rule no lock and no compare-and-swap is
// needed: each index has exactly one writer. The writer publishes with a
// release store and the other side reads with an acquire load, which is
// what makes the slot's contents visible before the index that covers it.
//
// Each side also keeps its own copy of the other side's index and refreshes
// it only when the ring looks full (producer) or empty (consumer). While
// the ring is neither, a push touches only the producer's cache line and
// the slot, and a pop only the consumer's line and the slot.

#include <atomic>
#include <bit>
#include <cstddef>
#include <type_traits>
#include <vector>

namespace ob {

// Assumed cache-line size. std::hardware_destructive_interference_size is
// the standard spelling, but GCC warns wherever it is used in a header
// because its value can differ between translation units.
inline constexpr std::size_t kCacheLine = 64;

template <typename T>
    requires std::is_nothrow_copy_assignable_v<T> &&
             std::is_nothrow_default_constructible_v<T>
class SpscRing {
public:
    // Holds at least `min_capacity` elements; rounded up to a power of two
    // so that wrapping is a mask. All memory is allocated here.
    explicit SpscRing(std::size_t min_capacity)
        : mask_(std::bit_ceil(min_capacity < 2 ? std::size_t{2} : min_capacity) - 1),
          slots_(mask_ + 1) {}

    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    // Producer thread only. False if the ring is full.
    [[nodiscard]] bool try_push(const T& value) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - head_seen_ > mask_) {
            head_seen_ = head_.load(std::memory_order_acquire);
            if (tail - head_seen_ > mask_) {
                return false;
            }
        }
        slots_[tail & mask_] = value;
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    // Consumer thread only. False if the ring is empty.
    [[nodiscard]] bool try_pop(T& out) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_seen_) {
            tail_seen_ = tail_.load(std::memory_order_acquire);
            if (head == tail_seen_) {
                return false;
            }
        }
        out = slots_[head & mask_];
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::size_t capacity() const noexcept { return mask_ + 1; }

    // Any thread. Exact only when both sides are idle; otherwise a number
    // that was true at some moment during the call.
    [[nodiscard]] std::size_t size() const noexcept {
        const std::size_t head = head_.load(std::memory_order_acquire);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        return tail - head;
    }

private:
    // The indices count pushes and pops since construction and are never
    // reduced; unsigned wrap-around keeps `tail - head` right regardless.

    // Consumer's line.
    alignas(kCacheLine) std::atomic<std::size_t> head_{0};
    std::size_t tail_seen_{0};
    // Producer's line.
    alignas(kCacheLine) std::atomic<std::size_t> tail_{0};
    std::size_t head_seen_{0};
    // Read by both, written by neither after construction.
    alignas(kCacheLine) const std::size_t mask_;
    std::vector<T> slots_;
};

}  // namespace ob
