// Replays a framed ITCH 5.0 file through the packet path on one line and on two, at
// the fault rates and seeds of tools/packet_recovery.cpp, and counts what the second
// line changes. Both lines are simulated inside the process.
#pragma once

#include <cstdint>
#include <cstdio>

#include "rob/packet_replay.hpp"

namespace day {

// True only when the file has messages for the stock, at least one rate was run and
// every run completes with the counts and book hash of the single thread replay and no
// mismatch. A seed other than 0 runs only the rate that has that seed, so the rates
// can run side by side. `requests` takes the requests of all runs together.
inline bool replay_with_two_lines(rob::mold::Bytes data, std::uint16_t locate, std::uint64_t only_seed = 0,
                                  std::uint64_t* requests = nullptr) {
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    const rob::ReplayResult clean = rob::replay_one_thread(data, locate);
    std::printf("single thread: messages %llu, parse errors %llu, mismatches %llu, book hash %016llx\n",
                u(clean.messages), u(clean.parse_errors), u(clean.mismatches), u(clean.book_hash));
    // A locate that names no stock leaves every message aside, which compares nothing.
    if (clean.applied[0] == 0 || clean.mismatches != 0 || clean.parse_errors != 0 || clean.truncated) return false;

    // Chances in a thousand of a packet being lost, sent twice and delayed.
    const rob::mold::Faults runs[] = {{1, 0, 0}, {10, 0, 0}, {50, 0, 0}, {100, 0, 0}, {10, 10, 10}};
    std::printf("\n| Lost | Sent twice | Delayed | Seed | Lines | Request delay, ticks | Lost toward the receiver, "
                "first line | Lost, second line | Lost requests | Gaps | Requests | Retransmits "
                "| Largest buffer, bytes | Discarded | Mismatches | Book hash |\n");
    std::printf("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
    bool all_equal = true;
    bool ran = false;
    std::uint64_t seed = 0;
    for (const rob::mold::Faults& faults : runs) {
        rob::mold::PacketReplayOptions options;
        options.faults = faults;
        options.seed = ++seed;
        if (only_seed != 0 && seed != only_seed) continue;
        ran = true;
        // One line, then two that ask at once, then two that wait one tick longer
        // than the latest packet can be.
        const struct {
            bool second_line;
            std::uint64_t request_delay;
        } setups[] = {{false, 0}, {true, 0}, {true, faults.max_delay + 1u}};
        for (const auto& setup : setups) {
            options.second_line = setup.second_line;
            options.second_faults = setup.second_line ? faults : rob::mold::Faults{};
            options.request_delay = setup.request_delay;
            rob::mold::MemoryLink link;
            const auto r = rob::mold::replay_through_packets(data, locate, options, link);
            if (!r) {
                std::fprintf(stderr, "the file cannot be cut into packets\n");
                return false;
            }
            std::printf("| %.1f%% | %.1f%% | %.1f%% | %llu | %d | %llu | %llu | %llu | %llu | %llu | %llu | %llu "
                        "| %zu | %llu | %llu | `%016llx` |\n",
                        faults.drop / 10.0, faults.duplicate / 10.0, faults.delay / 10.0, u(seed),
                        setup.second_line ? 2 : 1, u(setup.request_delay), u(r->downstream.dropped),
                        u(r->second.dropped), u(r->requests.dropped), u(r->receiver.gaps), u(r->receiver.requests),
                        u(r->retransmitted), r->receiver.max_held_bytes, u(r->receiver.discarded),
                        u(r->book.mismatches), u(r->book.book_hash));
            std::fflush(stdout);
            if (requests) *requests += r->receiver.requests;
            if (!r->complete || r->book != clean) {
                std::fprintf(stderr, "seed %llu, %d lines: %s and differs from the single thread replay: %s\n",
                             u(seed), setup.second_line ? 2 : 1, r->complete ? "complete" : "not complete",
                             r->book != clean ? "yes" : "no");
                all_equal = false;
            }
        }
    }
    return ran && all_equal;
}

}  // namespace day
