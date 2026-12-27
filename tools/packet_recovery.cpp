// Replays a framed ITCH 5.0 file through the MoldUDP64 packet path at several stated
// fault rates and compares each run with the single thread replay. The packets stay
// inside the process. The file is a slice written by scripts/fetch_itch.py.
// Usage: packet_recovery <slice file> <stock locate>
// Exits 0 only if every run completes with the same counts and book hash as the
// single thread replay, with no mismatch between the two books. A locate that changes
// no book fails, since it may name no stock in the file.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <vector>

#include "rob/locate.hpp"
#include "rob/packet_replay.hpp"

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: packet_recovery <slice file> <stock locate>\n");
        return 2;
    }
    const std::optional<std::uint16_t> parsed = rob::parse_locate(argv[2]);
    if (!parsed) {
        std::fprintf(stderr, "the stock locate must be a whole number from 0 to 65535\n");
        return 2;
    }
    const std::uint16_t locate = *parsed;
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    const std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    const rob::ReplayResult clean = rob::replay_one_thread(data, locate);
    std::printf("single thread: messages %llu, parse errors %llu, mismatches %llu, book hash %016llx\n",
                u(clean.messages), u(clean.parse_errors), u(clean.mismatches), u(clean.book_hash));
    if (clean.applied[0] == 0) {
        std::fprintf(stderr, "no message changed the book, so the stock locate may name another stock\n");
        return 1;
    }
    bool all_equal = clean.mismatches == 0 && clean.parse_errors == 0 && !clean.truncated;

    // Chances in a thousand of a packet being lost, sent twice and delayed.
    const rob::mold::Faults runs[] = {{1, 0, 0}, {10, 0, 0}, {50, 0, 0}, {100, 0, 0}, {10, 10, 10}};
    std::printf("\n| Lost | Sent twice | Delayed | Seed | Data packets | Lost packets | Lost requests | Gaps | Requests "
                "| Retransmits | Largest buffer, bytes | Discarded | Mismatches | Book hash |\n");
    std::printf("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
    std::uint64_t seed = 0;
    for (const rob::mold::Faults& faults : runs) {
        rob::mold::PacketReplayOptions options;
        options.faults = faults;
        options.seed = ++seed;
        rob::mold::MemoryLink link;
        const auto r = rob::mold::replay_through_packets(data, locate, options, link);
        if (!r) {
            std::fprintf(stderr, "the file cannot be cut into packets\n");
            return 1;
        }
        std::printf("| %.1f%% | %.1f%% | %.1f%% | %llu | %llu | %llu | %llu | %llu | %llu | %llu | %zu | %llu | %llu "
                    "| `%016llx` |\n",
                    faults.drop / 10.0, faults.duplicate / 10.0, faults.delay / 10.0, u(seed), u(r->data_packets),
                    u(r->downstream.dropped), u(r->requests.dropped), u(r->receiver.gaps), u(r->receiver.requests),
                    u(r->retransmitted), r->receiver.max_held_bytes, u(r->receiver.discarded), u(r->book.mismatches),
                    u(r->book.book_hash));
        std::fflush(stdout);
        if (!r->complete || r->book != clean) {
            std::fprintf(stderr, "seed %llu: %s and differs from the single thread replay: %s\n", u(seed),
                         r->complete ? "complete" : "not complete", r->book != clean ? "yes" : "no");
            all_equal = false;
        }
    }
    return all_equal ? 0 : 1;
}
