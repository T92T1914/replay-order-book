// Replays a framed ITCH 5.0 file through the reference book and the fast book and
// compares them after every message. The file is a slice written by
// scripts/fetch_itch.py. Usage: replay_compare <slice file> <stock locate>
// Exits 0 only if every message gave the same result and the same book state in both.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <span>
#include <vector>

#include "rob/fast_book.hpp"
#include "rob/reference_book.hpp"

static_assert(static_cast<int>(rob::Applied::Yes) == 0 && static_cast<int>(rob::Applied::Ignored) == 1 &&
                  static_cast<int>(rob::Applied::Rejected) == 2,
              "the counts below are indexed by Applied");

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: replay_compare <slice file> <stock locate>\n");
        return 2;
    }
    const auto locate = static_cast<std::uint16_t>(std::strtoul(argv[2], nullptr, 10));
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    const std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)),
                                         std::istreambuf_iterator<char>());

    rob::ReferenceBook ref(locate);
    rob::FastBook fast(locate, 1 << 16);
    rob::itch::FrameReader reader(data);

    std::uint64_t messages = 0, mismatches = 0, parse_errors = 0;
    std::array<std::uint64_t, 3> applied{};  // Yes, Ignored, Rejected
    std::size_t max_bid_levels = 0, max_ask_levels = 0, max_orders = 0;

    std::span<const std::uint8_t> frame;
    rob::itch::FrameReader::Next next;
    while ((next = reader.next(frame)) == rob::itch::FrameReader::Next::Frame) {
        const auto parsed = rob::itch::parse_message(frame);
        if (parsed.status != rob::itch::Status::Ok) {
            ++parse_errors;
            continue;
        }
        ++messages;
        const rob::Applied a = ref.apply(parsed.message);
        const rob::Applied b = fast.apply(parsed.message);
        ++applied[static_cast<std::size_t>(a)];
        const rob::Snapshot sa = ref.snapshot();
        const rob::Snapshot sb = fast.snapshot();
        if (a != b || !(sa == sb)) {
            if (++mismatches <= 5)
                std::fprintf(stderr, "mismatch at message %llu\n", static_cast<unsigned long long>(messages));
        }
        if (sa.bids.size() > max_bid_levels) max_bid_levels = sa.bids.size();
        if (sa.asks.size() > max_ask_levels) max_ask_levels = sa.asks.size();
        if (sa.orders > max_orders) max_orders = sa.orders;
    }
    if (next != rob::itch::FrameReader::Next::End) {
        std::fprintf(stderr, "the file ends inside a frame\n");
        return 2;
    }

    std::printf("messages %llu\napplied %llu\nignored %llu\nrejected %llu\n",
                static_cast<unsigned long long>(messages), static_cast<unsigned long long>(applied[0]),
                static_cast<unsigned long long>(applied[1]), static_cast<unsigned long long>(applied[2]));
    std::printf("parse_errors %llu\nmismatches %llu\n", static_cast<unsigned long long>(parse_errors),
                static_cast<unsigned long long>(mismatches));
    std::printf("max_bid_levels %zu\nmax_ask_levels %zu\nmax_orders %zu\n", max_bid_levels, max_ask_levels,
                max_orders);
    return (mismatches == 0 && parse_errors == 0) ? 0 : 1;
}
