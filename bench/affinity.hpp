#pragma once

// Pinning a thread to one logical CPU. Shared by the latency harness, the
// ITCH replay and the pipeline benchmark.

#include <cstddef>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sched.h>
#endif

namespace obbench {

// Pins the calling thread to one logical CPU, so a run is not migrated
// between cores mid-measurement and, on a hybrid CPU, so the core type is
// chosen rather than left to the scheduler. On Windows it also raises the
// process to the high priority class, which is what keeps other work from
// being scheduled onto that CPU. Returns false if the OS refused.
inline bool pin_to_cpu(std::size_t cpu) {
#if defined(_WIN32)
    if (cpu >= 8 * sizeof(DWORD_PTR)) {
        return false;
    }
    if (SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << cpu) == 0) {
        return false;
    }
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    return true;
#elif defined(__linux__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"  // the CPU_* macros
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    const bool ok = sched_setaffinity(0, sizeof(set), &set) == 0;
#pragma GCC diagnostic pop
    return ok;
#else
    static_cast<void>(cpu);
    return false;
#endif
}

}  // namespace obbench
