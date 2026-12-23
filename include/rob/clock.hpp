// The two clocks of the timing harness. TscClock reads the time stamp counter of an
// x86-64 processor and OsClock reads std::chrono::steady_clock, which is
// QueryPerformanceCounter in the Microsoft library.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>

#if defined(__x86_64__) || defined(_M_X64)
#define ROB_HAS_TSC 1
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#include <x86intrin.h>
#endif
#else
#define ROB_HAS_TSC 0
#endif

namespace rob {

struct OsClock {
    static constexpr const char* name = "steady_clock";
    static std::uint64_t now() {
        std::atomic_signal_fence(std::memory_order_seq_cst);
        const auto t = std::chrono::steady_clock::now().time_since_epoch();
        std::atomic_signal_fence(std::memory_order_seq_cst);
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t).count());
    }
};

#if ROB_HAS_TSC

struct TscClock {
    static constexpr const char* name = "rdtscp then lfence";
    // rdtscp waits until every earlier instruction has executed, and lfence keeps every
    // later one from starting before the counter was read. The signal fences keep the
    // compiler from moving memory accesses across the reading. They emit no instruction.
    static std::uint64_t now() {
        std::atomic_signal_fence(std::memory_order_seq_cst);
        unsigned int aux;
        const std::uint64_t t = __rdtscp(&aux);
        _mm_lfence();
        std::atomic_signal_fence(std::memory_order_seq_cst);
        return t;
    }
};

namespace detail {
struct CpuidRegisters {
    std::uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
};
inline CpuidRegisters cpuid(std::uint32_t leaf) {
    CpuidRegisters r;
#ifdef _MSC_VER
    int out[4];
    __cpuid(out, static_cast<int>(leaf));
    std::memcpy(&r, out, sizeof r);
#else
    __cpuid(leaf, r.eax, r.ebx, r.ecx, r.edx);
#endif
    return r;
}
}  // namespace detail

// True when the counter runs at one rate in every power state and rdtscp exists. The
// bits are EDX 8 of leaf 0x80000007 and EDX 27 of leaf 0x80000001.
inline bool tsc_is_usable() {
    if (detail::cpuid(0x80000000U).eax < 0x80000007U) return false;
    const bool invariant = (detail::cpuid(0x80000007U).edx >> 8 & 1U) != 0;
    const bool rdtscp = (detail::cpuid(0x80000001U).edx >> 27 & 1U) != 0;
    return invariant && rdtscp;
}

inline std::string cpu_brand() {
    if (detail::cpuid(0x80000000U).eax < 0x80000004U) return "unknown";
    char text[49] = {};
    for (std::uint32_t i = 0; i < 3; ++i) {
        const detail::CpuidRegisters r = detail::cpuid(0x80000002U + i);
        std::memcpy(text + 16 * i, &r, 16);
    }
    std::string s(text);
    s.erase(s.find_last_not_of(' ') + 1);
    s.erase(0, s.find_first_not_of(' '));
    return s;
}

#else

inline bool tsc_is_usable() { return false; }
inline std::string cpu_brand() { return "unknown"; }

#endif

inline void spin_pause() {
#if ROB_HAS_TSC
    _mm_pause();
#endif
}

}  // namespace rob
