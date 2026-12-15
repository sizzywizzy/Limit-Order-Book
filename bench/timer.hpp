#pragma once

// The benchmark timer: the TSC on x86-64, calibrated against steady_clock.
// Header-only so the latency harness, the ITCH replay and the pipeline
// benchmark read time the same way.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#define OBBENCH_HAVE_TSC 1
#endif

namespace obbench {

// A plain timestamp: cheap, not serialised. Use it to stamp a message as it
// passes; use ticks_begin/ticks_end to bracket a region. steady_clock's
// ~100 ns granularity on Windows cannot resolve a cancel, hence the TSC.
#if defined(OBBENCH_HAVE_TSC)
inline std::uint64_t ticks() noexcept { return __rdtsc(); }
inline const char* timer_name() noexcept { return "lfence+rdtsc..rdtscp+lfence"; }
#else
inline std::uint64_t ticks() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
}
inline const char* timer_name() noexcept { return "steady_clock"; }
#endif

// The two edges of a timed region.
//
// A bare rdtsc is not a serialising instruction: the CPU can execute it
// before the instructions ahead of it have finished. Here the instructions
// ahead of the first timestamp are the harness choosing a cancel target — a
// 64-bit division and a hash lookup — and the engine call depends on their
// result, so with a bare rdtsc that work lands inside the window. Measured
// with the engine call moved out of the window, it added about 50 ns to
// every cancel and reduce sample.
//
// So the opening edge is `lfence; rdtsc` (everything before it has retired)
// and the closing edge is `rdtscp; lfence` (everything before it has
// executed, nothing after it has started).
#if defined(OBBENCH_HAVE_TSC)
inline std::uint64_t ticks_begin() noexcept {
    _mm_lfence();
    return __rdtsc();
}
inline std::uint64_t ticks_end() noexcept {
    unsigned aux = 0;
    const std::uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    return t;
}
#else
inline std::uint64_t ticks_begin() noexcept { return ticks(); }
inline std::uint64_t ticks_end() noexcept { return ticks(); }
#endif

// Measures the tick rate against steady_clock over a fixed window. Invariant
// TSCs on every remotely modern x86 make one calibration at startup enough.
inline double calibrate_ticks_per_ns() {
    using clock = std::chrono::steady_clock;
    const auto wall0 = clock::now();
    const std::uint64_t t0 = ticks();
    while (clock::now() - wall0 < std::chrono::milliseconds(200)) {
    }
    const std::uint64_t t1 = ticks();
    const auto wall1 = clock::now();
    const auto ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(wall1 - wall0).count();
    return static_cast<double>(t1 - t0) / static_cast<double>(ns);
}

// Median cost, in ticks, of an empty timed region: ticks_begin() then
// ticks_end() with nothing between them. Every latency sample includes this
// much timer, so it is printed with each run. It is reported, not subtracted.
inline std::uint64_t timer_overhead_ticks() {
    constexpr std::size_t n = 100001;
    std::vector<std::uint64_t> d(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint64_t t0 = ticks_begin();
        const std::uint64_t t1 = ticks_end();
        d[i] = t1 - t0;
    }
    std::nth_element(d.begin(), d.begin() + n / 2, d.end());
    return d[n / 2];
}

}  // namespace obbench
