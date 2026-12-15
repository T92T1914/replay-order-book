// Tests for the reference book and the fast book. The directed tests state the
// expected book by hand, so the reference book is checked against numbers I worked
// out and not against itself. The stream test then feeds both books the same
// synthetic messages and compares their results and their whole state after
// every message. No Nasdaq data is used.
#include <cstdint>
#include <cstdio>
#include <unordered_map>
#include <vector>

#include "rob/fast_book.hpp"
#include "rob/reference_book.hpp"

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
using itch::Side;

constexpr std::uint16_t kLocate = 7;

itch::Header hdr(std::uint16_t locate = kLocate) { return itch::Header{locate, 0, 0}; }

itch::Message add(std::uint64_t ref, Side side, std::uint32_t shares, std::uint32_t price,
                  std::uint16_t locate = kLocate) {
    itch::AddOrder m;
    m.header = hdr(locate);
    m.order_ref = ref;
    m.side = side;
    m.shares = shares;
    m.price = price;
    return m;
}
itch::Message exec(std::uint64_t ref, std::uint32_t shares) {
    itch::OrderExecuted m;
    m.header = hdr();
    m.order_ref = ref;
    m.executed_shares = shares;
    return m;
}
itch::Message exec_price(std::uint64_t ref, std::uint32_t shares, std::uint32_t price) {
    itch::OrderExecutedWithPrice m;
    m.header = hdr();
    m.order_ref = ref;
    m.executed_shares = shares;
    m.price = price;
    return m;
}
itch::Message cancel(std::uint64_t ref, std::uint32_t shares) {
    itch::OrderCancel m;
    m.header = hdr();
    m.order_ref = ref;
    m.canceled_shares = shares;
    return m;
}
itch::Message del(std::uint64_t ref) {
    itch::OrderDelete m;
    m.header = hdr();
    m.order_ref = ref;
    return m;
}
itch::Message replace(std::uint64_t from, std::uint64_t to, std::uint32_t shares, std::uint32_t price) {
    itch::OrderReplace m;
    m.header = hdr();
    m.original_order_ref = from;
    m.new_order_ref = to;
    m.shares = shares;
    m.price = price;
    return m;
}

// Sends one message to a book and checks the result and the state it leaves.
template <typename Book>
void step(Book& b, const itch::Message& m, Applied want, const Snapshot& state, int line) {
    const Applied got = b.apply(m);
    if (got != want || !(b.snapshot() == state)) {
        std::fprintf(stderr, "directed step at line %d failed\n", line);
        ++failures;
    }
}
#define STEP(book, msg, want, ...) step(book, msg, want, Snapshot __VA_ARGS__, __LINE__)

template <typename Book>
void directed(Book b) {
    // Bids list best first, so the highest price comes first. Asks list lowest first.
    STEP(b, add(1, Side::Buy, 100, 1000000), Applied::Yes, {{{1000000, 100}}, {}, 1});
    STEP(b, add(2, Side::Buy, 50, 1000000), Applied::Yes, {{{1000000, 150}}, {}, 2});
    STEP(b, add(3, Side::Buy, 70, 1010000), Applied::Yes, {{{1010000, 70}, {1000000, 150}}, {}, 3});
    STEP(b, add(4, Side::Sell, 30, 1030000), Applied::Yes,
         {{{1010000, 70}, {1000000, 150}}, {{1030000, 30}}, 4});
    STEP(b, add(5, Side::Sell, 40, 1020000), Applied::Yes,
         {{{1010000, 70}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});

    // Another instrument and an unknown order are ignored.
    STEP(b, add(6, Side::Buy, 10, 990000, kLocate + 1), Applied::Ignored,
         {{{1010000, 70}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});
    STEP(b, del(99), Applied::Ignored,
         {{{1010000, 70}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});
    STEP(b, itch::Other{'S'}, Applied::Ignored,
         {{{1010000, 70}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});

    // Rejected messages leave the book as it was.
    STEP(b, add(1, Side::Sell, 5, 1050000), Applied::Rejected,
         {{{1010000, 70}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});
    STEP(b, add(8, Side::Sell, 0, 1050000), Applied::Rejected,
         {{{1010000, 70}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});
    STEP(b, exec(3, 71), Applied::Rejected,
         {{{1010000, 70}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});
    STEP(b, cancel(3, 0), Applied::Rejected,
         {{{1010000, 70}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});

    // A partial execution keeps the order. A full one removes it and its empty level.
    STEP(b, exec(3, 20), Applied::Yes, {{{1010000, 50}, {1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 5});
    STEP(b, exec_price(3, 50, 1015000), Applied::Yes,
         {{{1000000, 150}}, {{1020000, 40}, {1030000, 30}}, 4});

    // A cancel takes shares off one order and leaves the other at the same level.
    STEP(b, cancel(1, 40), Applied::Yes, {{{1000000, 110}}, {{1020000, 40}, {1030000, 30}}, 4});
    STEP(b, cancel(1, 60), Applied::Yes, {{{1000000, 50}}, {{1020000, 40}, {1030000, 30}}, 3});

    // A delete takes the whole order.
    STEP(b, del(2), Applied::Yes, {{}, {{1020000, 40}, {1030000, 30}}, 2});

    // A replace gives the order a new reference, size and price on the same side.
    STEP(b, replace(5, 50, 25, 1040000), Applied::Yes, {{}, {{1030000, 30}, {1040000, 25}}, 2});
    STEP(b, replace(4, 50, 10, 1040000), Applied::Rejected, {{}, {{1030000, 30}, {1040000, 25}}, 2});
    STEP(b, replace(4, 40, 0, 1040000), Applied::Rejected, {{}, {{1030000, 30}, {1040000, 25}}, 2});
    STEP(b, replace(4, 4, 35, 1030000), Applied::Yes, {{}, {{1030000, 35}, {1040000, 25}}, 2});
    STEP(b, replace(77, 78, 1, 1), Applied::Ignored, {{}, {{1030000, 35}, {1040000, 25}}, 2});
    STEP(b, del(4), Applied::Yes, {{}, {{1040000, 25}}, 1});
    STEP(b, del(50), Applied::Yes, {{}, {}, 0});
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
    std::uint32_t below(std::uint32_t n) { return static_cast<std::uint32_t>((next() >> 33) % n); }
};

struct Tally {
    long applied = 0, ignored = 0, rejected = 0;
};

// Feeds both books the same messages and compares them after every one.
Tally stream(std::uint64_t seed, std::size_t messages, std::uint32_t ref_stride, std::uint32_t levels) {
    Rng rng{seed};
    ReferenceBook ref(kLocate);
    FastBook fast(kLocate);
    Tally t;

    struct Live {
        std::uint64_t ref;
        std::uint32_t shares;
    };
    std::vector<Live> live;
    std::unordered_map<std::uint64_t, std::size_t> where;
    auto put = [&](std::uint64_t r, std::uint32_t n) {
        where[r] = live.size();
        live.push_back({r, n});
    };
    auto drop = [&](std::uint64_t r) {
        const std::size_t i = where[r];
        live[i] = live.back();
        where[live[i].ref] = i;
        live.pop_back();
        where.erase(r);
    };
    auto take = [&](std::uint64_t r, std::uint32_t n) {
        Live& o = live[where[r]];
        o.shares -= n;
        if (o.shares == 0) drop(r);
    };
    // Mirrors an applied message in the generator's list of live orders.
    auto track = [&](const itch::Message& m) {
        if (auto* a = std::get_if<itch::AddOrder>(&m)) {
            put(a->order_ref, a->shares);
        } else if (auto* e = std::get_if<itch::OrderExecuted>(&m)) {
            take(e->order_ref, e->executed_shares);
        } else if (auto* c = std::get_if<itch::OrderExecutedWithPrice>(&m)) {
            take(c->order_ref, c->executed_shares);
        } else if (auto* x = std::get_if<itch::OrderCancel>(&m)) {
            take(x->order_ref, x->canceled_shares);
        } else if (auto* d = std::get_if<itch::OrderDelete>(&m)) {
            drop(d->order_ref);
        } else if (auto* u = std::get_if<itch::OrderReplace>(&m)) {
            drop(u->original_order_ref);
            put(u->new_order_ref, u->shares);
        }
    };
    std::uint64_t next_ref = 1;
    auto fresh_ref = [&] { return (next_ref++) * ref_stride; };
    auto price = [&] { return 1000000 + rng.below(levels) * 100; };
    auto side = [&] { return rng.below(2) ? Side::Buy : Side::Sell; };
    auto pick = [&]() -> std::size_t { return rng.below(static_cast<std::uint32_t>(live.size())); };

    for (std::size_t i = 0; i < messages; ++i) {
        itch::Message m = itch::Other{'S'};
        const std::uint32_t dice = rng.below(100);
        const bool has_live = !live.empty();
        if (dice < 34 || !has_live) {
            const std::uint64_t r = fresh_ref();
            const Side sd = side();
            const std::uint32_t n = 1 + rng.below(500);
            const std::uint32_t pr = price();
            const std::uint16_t loc = rng.below(10) == 0 ? kLocate + 1 : kLocate;
            m = add(r, sd, n, pr, loc);
        } else if (dice < 48) {
            const Live& o = live[pick()];
            m = exec(o.ref, 1 + rng.below(o.shares));
        } else if (dice < 52) {
            const Live& o = live[pick()];
            const std::uint32_t n = 1 + rng.below(o.shares);
            m = exec_price(o.ref, n, price());
        } else if (dice < 62) {
            const Live& o = live[pick()];
            m = cancel(o.ref, 1 + rng.below(o.shares));
        } else if (dice < 74) {
            m = del(live[pick()].ref);
        } else if (dice < 88) {
            const std::uint64_t from = live[pick()].ref;
            const std::uint64_t to = fresh_ref();
            const std::uint32_t n = 1 + rng.below(500);
            m = replace(from, to, n, price());
        } else if (dice < 90) {
            const std::uint64_t r = live[pick()].ref;
            m = exec(r, 501 + rng.below(100));      // more than the order holds
        } else if (dice < 92) {
            const std::uint64_t r = live[pick()].ref;
            const Side sd = side();
            m = add(r, sd, 10, price());         // reference already in use
        } else if (dice < 94) {
            const std::uint64_t r = fresh_ref();
            const Side sd = side();
            m = add(r, sd, 0, price());               // no shares
        } else if (dice < 96) {
            m = del(next_ref * ref_stride + 12345);                 // reference nobody holds
        } else if (dice < 98) {
            const std::uint64_t from = live[pick()].ref;
            const std::uint64_t to = live[pick()].ref;
            m = replace(from, to, 5, price());  // new reference in use or same
        } else {
            m = itch::Other{'H'};
        }

        const Applied a = ref.apply(m);
        const Applied b = fast.apply(m);
        const Snapshot sa = ref.snapshot();
        const Snapshot sb = fast.snapshot();
        if (a != b || !(sa == sb)) {
            std::fprintf(stderr, "stream seed %llu diverged at message %zu\n",
                         static_cast<unsigned long long>(seed), i);
            ++failures;
            return t;
        }
        if (a == Applied::Yes) ++t.applied;
        else if (a == Applied::Ignored) ++t.ignored;
        else ++t.rejected;

        if (a == Applied::Yes) track(m);
    }
    return t;
}

}  // namespace

int main() {
    directed(ReferenceBook(kLocate));
    directed(FastBook(kLocate));

    // Narrow price range for busy levels, wide range for sparse ones, and reference
    // numbers that step by a large power of two to stress the hash table.
    struct Run {
        std::uint64_t seed;
        std::size_t messages;
        std::uint32_t stride;
        std::uint32_t levels;
    };
    const Run runs[] = {{1, 300000, 1, 40}, {2, 300000, 1048576, 40}, {3, 300000, 1, 5000}, {4, 100000, 3, 3}};
    for (const Run& r : runs) {
        const Tally t = stream(r.seed, r.messages, r.stride, r.levels);
        std::printf("seed %llu: %ld applied, %ld ignored, %ld rejected\n",
                    static_cast<unsigned long long>(r.seed), t.applied, t.ignored, t.rejected);
        CHECK(t.applied > static_cast<long>(r.messages) / 2);
        CHECK(t.ignored > 0);
        CHECK(t.rejected > 0);
    }
    if (failures == 0) std::puts("all book tests passed");
    return failures == 0 ? 0 : 1;
}
