// Checks that the replay through the queue ends where the replay on one thread ends,
// and that the hash and the counts notice a stream that differs.
#include <cstdint>
#include <cstdio>
#include <vector>

#include "rob/replay.hpp"
#include "synthetic_feed.hpp"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using namespace rob;

void same_through_the_queue(const std::vector<std::uint8_t>& data, std::uint64_t messages) {
    const ReplayResult one = replay_one_thread(data, synthetic::kLocate);
    CHECK(one.messages == messages);
    CHECK(one.mismatches == 0);
    CHECK(one.parse_errors == 0);
    CHECK(!one.truncated);
    CHECK(one.applied[0] > messages * 8 / 10);
    CHECK(one.applied[1] > 0);
    CHECK(one.applied[2] == 0);
    CHECK(one.max_orders >= 50);
    for (std::size_t capacity : {1, 2, 1024}) CHECK(replay_through_queue(data, synthetic::kLocate, capacity) == one);
}

void hash_notices_a_difference(const std::vector<std::uint8_t>& data) {
    const ReplayResult one = replay_one_thread(data, synthetic::kLocate);
    // The share count of the first order of the instrument changes by one.
    std::vector<std::uint8_t> changed = data;
    std::size_t pos = 0;
    while (changed[pos + 2] != 'A' || changed[pos + 4] != synthetic::kLocate)
        pos += 2 + ((static_cast<std::size_t>(changed[pos]) << 8) | changed[pos + 1]);
    changed[pos + 2 + 23] ^= 1;
    const ReplayResult other = replay_one_thread(changed, synthetic::kLocate);
    CHECK(other.mismatches == 0);
    CHECK(other.book_hash != one.book_hash);
}

void damaged_data(const std::vector<std::uint8_t>& data) {
    // A file that ends inside a frame, and a message with a length its type does not allow.
    std::vector<std::uint8_t> cut(data.begin(), data.end() - 1);
    const ReplayResult one = replay_one_thread(cut, synthetic::kLocate);
    CHECK(one.truncated);
    CHECK(replay_through_queue(cut, synthetic::kLocate, 8) == one);

    std::vector<std::uint8_t> bad = {0, 2, 'D', 0};
    bad.insert(bad.end(), data.begin(), data.end());
    const ReplayResult two = replay_through_queue(bad, synthetic::kLocate, 8);
    CHECK(two.parse_errors == 1);
    CHECK(two == replay_one_thread(bad, synthetic::kLocate));
}

}  // namespace

int main() {
    const std::vector<std::uint8_t> data = synthetic::Feed(1).make(20000);
    same_through_the_queue(data, 20000);
    hash_notices_a_difference(data);
    damaged_data(data);
    if (failures == 0) std::puts("all replay tests passed");
    return failures == 0 ? 0 : 1;
}
