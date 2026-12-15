#pragma once

#include <cstddef>
#include <span>

#include "ob/events.hpp"

// Rebuilding a book from a recorded event stream (DECISIONS.md 015).

namespace ob {

// Feeds `log` to `book.replay()` in order. Returns log.size() when every
// event was applied; otherwise the index of the first event that did not fit
// the book's state at that point, with every earlier event applied and that
// one not.
//
// `book` should be empty and have the geometry (base price, ticks, capacity)
// of the book that wrote the log. Nothing is emitted and no matching runs.
template <typename Book>
[[nodiscard]] std::size_t rebuild(Book& book, std::span<const Event> log) noexcept {
    for (std::size_t i = 0; i < log.size(); ++i) {
        if (!book.replay(log[i])) {
            return i;
        }
    }
    return log.size();
}

}  // namespace ob
