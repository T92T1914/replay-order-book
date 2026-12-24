// Replays framed ITCH 5.0 messages through the reference book and the fast book and
// compares them after every message, on one thread or with the queue between the
// parser and the books. Both ways fill the same record, so they can be compared.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <thread>

#include "rob/fast_book.hpp"
#include "rob/reference_book.hpp"
#include "rob/spsc_queue.hpp"

namespace rob {

inline constexpr std::uint64_t kHashStart = 0xCBF29CE484222325ULL;

inline std::uint64_t hash_word(std::uint64_t h, std::uint64_t word) {
    h = (h ^ word) * 0x9E3779B97F4A7C15ULL;
    return h ^ (h >> 32);
}

// Folds the whole visible state of a book into `h`: both sides, level by level, and
// the number of live orders.
inline std::uint64_t hash_state(std::uint64_t h, const Snapshot& s) {
    h = hash_word(h, s.orders);
    for (const auto* side : {&s.bids, &s.asks}) {
        h = hash_word(h, side->size());
        for (const Level& l : *side) h = hash_word(hash_word(h, l.price), l.shares);
    }
    return h;
}

struct ReplayResult {
    std::uint64_t messages = 0;
    std::uint64_t parse_errors = 0;
    std::uint64_t mismatches = 0;
    std::uint64_t first_mismatch = 0;         // counted from 1, or 0 for none
    std::array<std::uint64_t, 3> applied{};   // Yes, Ignored, Rejected
    std::size_t max_bid_levels = 0;
    std::size_t max_ask_levels = 0;
    std::size_t max_orders = 0;
    bool truncated = false;                   // the data ended inside a frame
    // Folds the result and the state of the fast book after every message, so two
    // replays with the same hash went through the same states in the same order.
    std::uint64_t book_hash = kHashStart;

    friend bool operator==(const ReplayResult&, const ReplayResult&) = default;
};

namespace detail {

static_assert(static_cast<int>(Applied::Yes) == 0 && static_cast<int>(Applied::Ignored) == 1 &&
                  static_cast<int>(Applied::Rejected) == 2,
              "ReplayResult::applied is indexed by Applied");

class ComparedBooks {
public:
    explicit ComparedBooks(std::uint16_t locate) : ref_(locate), fast_(locate, 1 << 16) {}

    void apply(const itch::Message& m, ReplayResult& r) {
        ++r.messages;
        const Applied a = ref_.apply(m);
        const Applied b = fast_.apply(m);
        ++r.applied[static_cast<std::size_t>(a)];
        const Snapshot sa = ref_.snapshot();
        const Snapshot sb = fast_.snapshot();
        if ((a != b || !(sa == sb)) && ++r.mismatches == 1) r.first_mismatch = r.messages;
        if (sa.bids.size() > r.max_bid_levels) r.max_bid_levels = sa.bids.size();
        if (sa.asks.size() > r.max_ask_levels) r.max_ask_levels = sa.asks.size();
        if (sa.orders > r.max_orders) r.max_orders = sa.orders;
        r.book_hash = hash_state(hash_word(r.book_hash, static_cast<std::uint64_t>(b)), sb);
    }

private:
    ReferenceBook ref_;
    FastBook fast_;
};

// Calls `sink` with every message that parses.
template <typename Sink>
void read_messages(std::span<const std::uint8_t> data, std::uint64_t& parse_errors, bool& truncated, Sink sink) {
    itch::FrameReader reader(data);
    std::span<const std::uint8_t> frame;
    itch::FrameReader::Next next;
    while ((next = reader.next(frame)) == itch::FrameReader::Next::Frame) {
        const auto parsed = itch::parse_message(frame);
        if (parsed.status == itch::Status::Ok) sink(parsed.message);
        else ++parse_errors;
    }
    truncated = next == itch::FrameReader::Next::Truncated;
}

}  // namespace detail

inline ReplayResult replay_one_thread(std::span<const std::uint8_t> data, std::uint16_t locate) {
    ReplayResult r;
    detail::ComparedBooks books(locate);
    detail::read_messages(data, r.parse_errors, r.truncated, [&](const itch::Message& m) { books.apply(m, r); });
    return r;
}

// The parser runs on a thread of its own and hands every message to the books on the
// calling thread through the queue. An empty element marks the end.
inline ReplayResult replay_through_queue(std::span<const std::uint8_t> data, std::uint16_t locate,
                                         std::size_t capacity) {
    SpscQueue<std::optional<itch::Message>> queue(capacity);
    ReplayResult r;
    detail::ComparedBooks books(locate);
    std::uint64_t parse_errors = 0;
    bool truncated = false;
    std::thread handler([&] {
        const auto push = [&](const std::optional<itch::Message>& m) {
            while (!queue.try_push(m)) std::this_thread::yield();
        };
        detail::read_messages(data, parse_errors, truncated, push);
        push(std::nullopt);
    });
    for (std::optional<itch::Message> m;;) {
        while (!queue.try_pop(m)) std::this_thread::yield();
        if (!m) break;
        books.apply(*m, r);
    }
    handler.join();
    r.parse_errors = parse_errors;
    r.truncated = truncated;
    return r;
}

}  // namespace rob
