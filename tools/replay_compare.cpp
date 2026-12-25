// Replays a framed ITCH 5.0 file through the reference book and the fast book and
// compares them after every message. It does this twice, once on one thread and once
// with the parser on a second thread and the queue in between, and compares the two
// replays. The file is a slice written by scripts/fetch_itch.py.
// Usage: replay_compare <slice file> <stock locate> [queue capacity]
// Exits 0 only if at least one message changed the book, every message gave the same
// result and the same book state in both books, and both replays went through the same
// states. A locate that names no stock in the file would otherwise compare empty books.
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string_view>
#include <system_error>
#include <vector>

#include "rob/replay.hpp"

namespace {

void print(const char* name, const rob::ReplayResult& r) {
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    std::printf("%s\n", name);
    std::printf("  messages %llu\n  applied %llu\n  ignored %llu\n  rejected %llu\n", u(r.messages), u(r.applied[0]),
                u(r.applied[1]), u(r.applied[2]));
    std::printf("  parse_errors %llu\n  mismatches %llu\n", u(r.parse_errors), u(r.mismatches));
    std::printf("  max_bid_levels %zu\n  max_ask_levels %zu\n  max_orders %zu\n", r.max_bid_levels, r.max_ask_levels,
                r.max_orders);
    std::printf("  book_hash %016llx\n", u(r.book_hash));
    if (r.mismatches != 0) std::fprintf(stderr, "%s: first mismatch at message %llu\n", name, u(r.first_mismatch));
    if (r.truncated) std::fprintf(stderr, "%s: the file ends inside a frame\n", name);
}

bool clean(const rob::ReplayResult& r) { return r.mismatches == 0 && r.parse_errors == 0 && !r.truncated; }

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) {
        std::fprintf(stderr, "usage: replay_compare <slice file> <stock locate> [queue capacity]\n");
        return 2;
    }
    const std::string_view text = argv[2];
    std::uint16_t locate = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), locate);
    if (error != std::errc{} || end != text.data() + text.size()) {
        std::fprintf(stderr, "the stock locate must be a whole number from 0 to 65535\n");
        return 2;
    }
    const std::size_t capacity = argc == 4 ? static_cast<std::size_t>(std::strtoull(argv[3], nullptr, 10)) : 1024;
    if (!std::has_single_bit(capacity)) {
        std::fprintf(stderr, "the queue capacity must be a power of two\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    const std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    const rob::ReplayResult one = rob::replay_one_thread(data, locate);
    print("one thread", one);
    const rob::ReplayResult two = rob::replay_through_queue(data, locate, capacity);
    print("two threads", two);
    std::printf("same replay %s\n", one == two ? "yes" : "no");
    if (one.applied[0] == 0) {
        std::fprintf(stderr, "no message changed the book, so the stock locate may name another stock\n");
        return 1;
    }
    return clean(one) && clean(two) && one == two ? 0 : 1;
}
