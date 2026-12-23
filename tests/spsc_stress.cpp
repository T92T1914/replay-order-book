// Sends sequence numbers through the queue between two threads and checks that every
// one arrives once, in order and whole. Usage: spsc_stress <count> <capacity>
// The ThreadSanitizer job runs the same program, and the planted tests build it
// against a queue with one memory order weakened.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "rob/spsc_queue.hpp"

namespace {

// The payload is a function of the sequence number, so a slot read before its write
// finished, or after it was written again, does not match.
struct Item {
    std::uint64_t seq = 0;
    std::uint64_t payload = 0;
};

std::uint64_t mix(std::uint64_t x) {
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

// Depends on the order of the payloads as well as on their values.
std::uint64_t fold(std::uint64_t sum, std::uint64_t payload) {
    return (sum ^ payload) * 0x100000001B3ULL;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: spsc_stress <count> <capacity>\n");
        return 2;
    }
    const std::uint64_t count = std::strtoull(argv[1], nullptr, 10);
    const std::size_t capacity = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
    if (count == 0) {
        std::fprintf(stderr, "the count must be at least 1\n");
        return 2;
    }

    rob::SpscQueue<Item> queue(capacity);
    std::uint64_t sent = 0, full = 0;

    std::thread producer([&] {
        for (std::uint64_t i = 0; i < count; ++i) {
            const Item item{i, mix(i)};
            while (!queue.try_push(item)) {
                ++full;
                std::this_thread::yield();
            }
            sent = fold(sent, item.payload);
        }
    });

    // The consumer always takes `count` items, so the producer can finish even after a
    // bad item. A lost item leaves it waiting until the time limit of the test.
    std::uint64_t received = 0, empty = 0, bad = 0;
    for (std::uint64_t i = 0; i < count; ++i) {
        Item item;
        while (!queue.try_pop(item)) {
            ++empty;
            std::this_thread::yield();
        }
        if (item.seq != i || item.payload != mix(i)) {
            if (++bad <= 5)
                std::fprintf(stderr, "position %llu held sequence %llu\n", static_cast<unsigned long long>(i),
                             static_cast<unsigned long long>(item.seq));
        }
        received = fold(received, item.payload);
    }
    producer.join();

    Item extra;
    const bool left_over = queue.try_pop(extra);
    std::printf("count %llu\ncapacity %zu\nout of order or damaged %llu\n", static_cast<unsigned long long>(count),
                capacity, static_cast<unsigned long long>(bad));
    std::printf("checksum sent %016llx\nchecksum received %016llx\n", static_cast<unsigned long long>(sent),
                static_cast<unsigned long long>(received));
    std::printf("full %llu\nempty %llu\nleft over %d\n", static_cast<unsigned long long>(full),
                static_cast<unsigned long long>(empty), left_over ? 1 : 0);
    return (bad == 0 && sent == received && !left_over) ? 0 : 1;
}
