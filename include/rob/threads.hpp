// Pins the calling thread to one logical processor, says which physical core a logical
// processor belongs to, and reads how much processor time the machine and the calling
// thread have used.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "rob/clock.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vector>
#elif defined(__linux__)
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <fstream>
#endif

namespace rob {

// Returns false when the system refuses, for example because the processor does not exist.
inline bool pin_this_thread([[maybe_unused]] unsigned cpu) {
#ifdef _WIN32
    if (cpu >= 8 * sizeof(DWORD_PTR)) return false;
    return SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << cpu) != 0;
#elif defined(__linux__)
    if (cpu >= CPU_SETSIZE) return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return sched_setaffinity(0, sizeof set, &set) == 0;
#else
    return false;
#endif
}

// The logical processors that share the physical core of `cpu`, as text that is equal
// for two processors of the same core. Empty when the system does not say.
inline std::string core_of([[maybe_unused]] unsigned cpu) {
#ifdef _WIN32
    if (cpu >= 8 * sizeof(KAFFINITY)) return {};
    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
    std::vector<char> buffer(bytes);
    if (bytes == 0 || !GetLogicalProcessorInformationEx(
                          RelationProcessorCore,
                          reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data()), &bytes))
        return {};
    for (DWORD at = 0; at < bytes;) {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + at);
        const GROUP_AFFINITY& core = info->Processor.GroupMask[0];
        if (core.Group == 0 && (core.Mask >> cpu & 1) != 0) {
            std::string list;
            for (unsigned i = 0; i < 8 * sizeof(KAFFINITY); ++i)
                if ((core.Mask >> i & 1) != 0) list += (list.empty() ? "" : ",") + std::to_string(i);
            return list;
        }
        at += info->Size;
    }
    return {};
#elif defined(__linux__)
    std::ifstream in("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/topology/thread_siblings_list");
    std::string list;
    std::getline(in, list);
    return list;
#else
    return {};
#endif
}

// Processor time summed over all logical processors, in seconds since the machine
// started, and the part this process used itself since it started.
struct ProcessorTime {
    double idle = 0, total = 0, own = 0;
};

inline std::optional<ProcessorTime> processor_time() {
#ifdef _WIN32
    const auto seconds = [](const FILETIME& t) {
        return static_cast<double>((std::uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime) * 1e-7;
    };
    FILETIME idle, kernel, user, created, ended, own_kernel, own_user;
    if (!GetSystemTimes(&idle, &kernel, &user)) return std::nullopt;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &own_kernel, &own_user)) return std::nullopt;
    // The kernel time of the machine includes its idle time.
    return ProcessorTime{seconds(idle), seconds(kernel) + seconds(user), seconds(own_kernel) + seconds(own_user)};
#elif defined(__linux__)
    // user nice system idle iowait irq softirq steal
    std::ifstream in("/proc/stat");
    std::string name;
    double field[8];
    in >> name;
    for (double& f : field) in >> f;
    rusage own;
    const double per_second = static_cast<double>(sysconf(_SC_CLK_TCK));
    if (!in || name != "cpu" || per_second <= 0 || getrusage(RUSAGE_SELF, &own) != 0) return std::nullopt;
    ProcessorTime t;
    for (const double f : field) t.total += f / per_second;
    t.idle = (field[3] + field[4]) / per_second;
    const auto seconds = [](const timeval& v) { return static_cast<double>(v.tv_sec) + static_cast<double>(v.tv_usec) * 1e-6; };
    t.own = seconds(own.ru_utime) + seconds(own.ru_stime);
    return t;
#else
    return std::nullopt;
#endif
}

// How long the calling thread has had a processor, and a clock that also runs while it
// has none, in the same unit. The ratio of two differences is the share of the time in
// which the thread could run at all.
struct ThreadTime {
    std::uint64_t own = 0, elapsed = 0;
};

inline std::optional<ThreadTime> thread_time() {
#if defined(_WIN32) && ROB_HAS_TSC
    // Microsoft does not document the unit. docs/timing-method.md says how it was checked.
    ULONG64 cycles = 0;
    if (!tsc_is_usable() || !QueryThreadCycleTime(GetCurrentThread(), &cycles)) return std::nullopt;
    return ThreadTime{cycles, TscClock::now()};
#elif defined(__linux__)
    timespec own{}, now{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &own) != 0 || clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return std::nullopt;
    const auto ns = [](const timespec& t) {
        return static_cast<std::uint64_t>(t.tv_sec) * 1000000000 + static_cast<std::uint64_t>(t.tv_nsec);
    };
    return ThreadTime{ns(own), ns(now)};
#else
    return std::nullopt;
#endif
}

}  // namespace rob
