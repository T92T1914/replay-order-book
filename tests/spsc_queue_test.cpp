// Single thread tests for the queue: its limits, its order across the wrap of the
// ring, and the lifetime of the elements it holds. tests/spsc_stress.cpp runs it
// between two threads.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <stdexcept>
#include <utility>

#include "rob/spsc_queue.hpp"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using rob::SpscQueue;

template <typename Exception>
bool capacity_throws(std::size_t capacity) {
    try {
        SpscQueue<std::uint64_t> q(capacity);
    } catch (const Exception&) {
        return true;
    }
    return false;
}

void capacities() {
    CHECK(capacity_throws<std::invalid_argument>(0));
    CHECK(capacity_throws<std::invalid_argument>(3));
    CHECK(capacity_throws<std::invalid_argument>(1000));
    // The largest power of two is too many bytes once each slot takes eight.
    CHECK(capacity_throws<std::length_error>(~(~std::size_t{0} >> 1)));
    CHECK(SpscQueue<std::uint64_t>(1).capacity() == 1);
    CHECK(SpscQueue<std::uint64_t>(1024).capacity() == 1024);
}

void full_and_empty() {
    for (std::size_t capacity : {1, 2, 8}) {
        SpscQueue<int> q(capacity);
        int out = -1;
        CHECK(!q.try_pop(out));
        CHECK(out == -1);
        // Every slot is usable, and a refused push changes nothing.
        for (std::size_t i = 0; i < capacity; ++i) CHECK(q.try_push(static_cast<int>(i)));
        CHECK(!q.try_push(99));
        CHECK(!q.try_push(99));
        for (std::size_t i = 0; i < capacity; ++i) {
            CHECK(q.try_pop(out));
            CHECK(out == static_cast<int>(i));
        }
        out = -1;
        CHECK(!q.try_pop(out));
        CHECK(out == -1);
        // One free slot is enough for one push after the queue was full.
        for (std::size_t i = 0; i < capacity; ++i) CHECK(q.try_push(7));
        CHECK(q.try_pop(out));
        CHECK(q.try_push(8));
        CHECK(!q.try_push(9));
    }
}

// A small generator that gives the same stream for the same seed on every platform.
struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 2685821657736338717ULL;
    }
};

// Pushes and pops in random bursts and compares every result with a std::deque, so
// the ring wraps more than a thousand times at each capacity.
void wraparound() {
    for (std::size_t capacity : {1, 2, 4, 64}) {
        SpscQueue<std::uint64_t> q(capacity);
        std::deque<std::uint64_t> model;
        Rng rng{capacity};
        std::uint64_t pushed = 0;
        const int before = failures;
        for (int step = 0; step < 200000 && failures == before; ++step) {
            const std::uint64_t dice = rng.next() >> 40;
            const bool pushing = (dice & 1) != 0;
            for (std::uint64_t n = 1 + (dice >> 1) % capacity; n != 0; --n) {
                if (pushing) {
                    const bool room = model.size() < capacity;
                    CHECK(q.try_push(pushed) == room);
                    if (room) model.push_back(pushed++);
                } else {
                    std::uint64_t out = ~std::uint64_t{0};
                    const bool some = !model.empty();
                    CHECK(q.try_pop(out) == some);
                    if (some) {
                        CHECK(out == model.front());
                        model.pop_front();
                    }
                }
            }
        }
        CHECK(pushed > 1000 * capacity);
    }
}

// Counts its constructions and destructions, moved from objects included.
struct Counted {
    static inline long constructed = 0;
    static inline long destroyed = 0;
    static long live() { return constructed - destroyed; }

    int value = 0;
    explicit Counted(int v) : value(v) { ++constructed; }
    Counted(const Counted& o) : value(o.value) { ++constructed; }
    Counted(Counted&& o) noexcept : value(o.value) { ++constructed; }
    Counted& operator=(const Counted&) = default;
    Counted& operator=(Counted&&) = default;
    ~Counted() { ++destroyed; }
};

void lifetimes() {
    Counted::constructed = Counted::destroyed = 0;
    {
        SpscQueue<Counted> q(4);
        CHECK(Counted::constructed == 0);  // an empty slot holds no object
        Counted out(-1);
        for (int i = 0; i < 1000; ++i) {
            CHECK(q.try_emplace(2 * i));
            CHECK(q.try_emplace(2 * i + 1));
            CHECK(Counted::live() == 1 + 2);
            CHECK(q.try_pop(out) && out.value == 2 * i);
            CHECK(q.try_pop(out) && out.value == 2 * i + 1);
            CHECK(Counted::live() == 1);
        }
        for (int i = 0; i < 4; ++i) CHECK(q.try_emplace(i));
        const long made = Counted::constructed;
        CHECK(!q.try_emplace(4));
        CHECK(Counted::constructed == made);  // a full queue constructs nothing
        CHECK(q.try_pop(out) && out.value == 0);
        CHECK(q.try_emplace(4));  // four left, and they span the end of the ring
        CHECK(Counted::live() == 1 + 4);
    }
    CHECK(Counted::constructed == 2006);
    CHECK(Counted::live() == 0);
}

void move_only() {
    SpscQueue<std::unique_ptr<int>> q(1);
    CHECK(q.try_push(std::make_unique<int>(1)));
    auto second = std::make_unique<int>(2);
    CHECK(!q.try_push(std::move(second)));
    CHECK(second != nullptr && *second == 2);  // a refused push does not take the value
    std::unique_ptr<int> out;
    CHECK(q.try_pop(out) && *out == 1);
    CHECK(q.try_push(std::move(second)));
    CHECK(second == nullptr);
}

struct Throws {
    int value = 0;
    Throws() = default;
    explicit Throws(int v) : value(v) {
        if (v < 0) throw std::runtime_error("negative");
    }
};

void throwing_constructor() {
    SpscQueue<Throws> q(2);
    CHECK(q.try_emplace(1));
    bool threw = false;
    try {
        q.try_emplace(-1);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(q.try_emplace(2));
    Throws out;
    CHECK(q.try_pop(out) && out.value == 1);
    CHECK(q.try_pop(out) && out.value == 2);
    CHECK(!q.try_pop(out));
}

struct alignas(16) Wide {
    std::uint64_t a = 0, b = 0;
};

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)  // the padding from alignas is the point
#endif
// Records whether every object it is built into sits on its own alignment.
struct alignas(256) Aligned {
    static inline bool all_aligned = true;
    Aligned() { note(); }
    Aligned(const Aligned&) { note(); }
    Aligned& operator=(const Aligned&) = default;
    void note() const { all_aligned &= reinterpret_cast<std::uintptr_t>(this) % 256 == 0; }
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

void alignment() {
    static_assert(alignof(SpscQueue<char>) == rob::kCacheLine);
    static_assert(sizeof(SpscQueue<Wide>) == 3 * rob::kCacheLine);
    SpscQueue<Aligned> q(4);
    for (int i = 0; i < 4; ++i) CHECK(q.try_emplace());
    CHECK(Aligned::all_aligned);
}

}  // namespace

int main() {
    capacities();
    full_and_empty();
    wraparound();
    lifetimes();
    move_only();
    throwing_constructor();
    alignment();
    if (failures == 0) std::puts("all queue tests passed");
    return failures == 0 ? 0 : 1;
}
