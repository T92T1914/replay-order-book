// The fast book. Each side is one sorted array of price levels with the best
// price at the back, so the levels that change most sit together at the end and
// an insert near the top moves few bytes. Live orders sit in a flat table with
// open addressing, linear probing and backward shift deletion, so a lookup reads
// consecutive memory and a delete leaves no tombstones.
#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <variant>
#include <vector>

#include "rob/book.hpp"
#include "rob/itch.hpp"

namespace rob {

class FastBook {
public:
    explicit FastBook(std::uint16_t stock_locate, std::size_t expected_orders = 16)
        : locate_(stock_locate) {
        std::size_t cap = 16;
        while (cap < expected_orders * 2) cap *= 2;
        table_.assign(cap, Slot{});
    }

    Applied apply(const itch::Message& m) {
        switch (m.index()) {
            case 0: return on(std::get<0>(m));
            case 1: return reduce(std::get<1>(m).order_ref, std::get<1>(m).executed_shares);
            case 2: return reduce(std::get<2>(m).order_ref, std::get<2>(m).executed_shares);
            case 3: return reduce(std::get<3>(m).order_ref, std::get<3>(m).canceled_shares);
            case 4: return on(std::get<4>(m));
            case 5: return on(std::get<5>(m));
            default: return Applied::Ignored;
        }
    }

    Snapshot snapshot() const {
        Snapshot s;
        s.orders = count_;
        s.bids.assign(bids_.rbegin(), bids_.rend());
        s.asks.assign(asks_.rbegin(), asks_.rend());
        return s;
    }

private:
    // A slot is empty when its side byte is zero.
    struct Slot {
        std::uint64_t ref = 0;
        std::uint32_t price = 0;
        std::uint32_t shares = 0;
        char side = 0;
    };

    std::size_t home(std::uint64_t ref) const {
        return static_cast<std::size_t>((ref * 0x9E3779B97F4A7C15ULL) >> 32) & (table_.size() - 1);
    }

    Slot* find(std::uint64_t ref) {
        const std::size_t mask = table_.size() - 1;
        for (std::size_t i = home(ref);; i = (i + 1) & mask) {
            if (table_[i].side == 0) return nullptr;
            if (table_[i].ref == ref) return &table_[i];
        }
    }

    void insert(std::uint64_t ref, itch::Side side, std::uint32_t price, std::uint32_t shares) {
        if ((count_ + 1) * 2 > table_.size()) grow();
        const std::size_t mask = table_.size() - 1;
        std::size_t i = home(ref);
        while (table_[i].side != 0) i = (i + 1) & mask;
        table_[i] = Slot{ref, price, shares, static_cast<char>(side)};
        ++count_;
    }

    void grow() {
        std::vector<Slot> old(table_.size() * 2);
        old.swap(table_);
        count_ = 0;
        for (const Slot& s : old)
            if (s.side != 0) insert(s.ref, static_cast<itch::Side>(s.side), s.price, s.shares);
    }

    void erase(Slot* slot) {
        const std::size_t mask = table_.size() - 1;
        std::size_t i = static_cast<std::size_t>(slot - table_.data());
        std::size_t j = i;
        for (;;) {
            j = (j + 1) & mask;
            if (table_[j].side == 0) break;
            const std::size_t k = home(table_[j].ref);
            // The entry at j may move to i only if its home is not in the cyclic range (i, j].
            const bool stays = i <= j ? (i < k && k <= j) : (i < k || k <= j);
            if (stays) continue;
            table_[i] = table_[j];
            i = j;
        }
        table_[i] = Slot{};
        --count_;
    }

    // Bids rise toward the back and asks fall toward the back, so the best price is last.
    static bool worse(bool bid, std::uint32_t a, std::uint32_t b) { return bid ? a < b : a > b; }

    std::vector<Level>& side_levels(itch::Side side) { return side == itch::Side::Buy ? bids_ : asks_; }

    void add_level(itch::Side side, std::uint32_t price, std::uint32_t shares) {
        const bool bid = side == itch::Side::Buy;
        auto& v = side_levels(side);
        auto it = std::lower_bound(v.begin(), v.end(), price,
                                   [bid](const Level& l, std::uint32_t p) { return worse(bid, l.price, p); });
        if (it != v.end() && it->price == price) it->shares += shares;
        else v.insert(it, Level{price, shares});
    }

    void take_level(itch::Side side, std::uint32_t price, std::uint32_t shares) {
        const bool bid = side == itch::Side::Buy;
        auto& v = side_levels(side);
        auto it = std::lower_bound(v.begin(), v.end(), price,
                                   [bid](const Level& l, std::uint32_t p) { return worse(bid, l.price, p); });
        assert(it != v.end() && it->price == price && it->shares >= shares);
        it->shares -= shares;
        if (it->shares == 0) v.erase(it);
    }

    Applied reduce(std::uint64_t ref, std::uint32_t shares) {
        Slot* s = find(ref);
        if (s == nullptr) return Applied::Ignored;
        if (shares == 0 || shares > s->shares) return Applied::Rejected;
        take_level(static_cast<itch::Side>(s->side), s->price, shares);
        s->shares -= shares;
        if (s->shares == 0) erase(s);
        return Applied::Yes;
    }

    Applied on(const itch::AddOrder& m) {
        if (m.header.stock_locate != locate_) return Applied::Ignored;
        if (m.shares == 0 || find(m.order_ref) != nullptr) return Applied::Rejected;
        insert(m.order_ref, m.side, m.price, m.shares);
        add_level(m.side, m.price, m.shares);
        return Applied::Yes;
    }

    Applied on(const itch::OrderDelete& m) {
        Slot* s = find(m.order_ref);
        if (s == nullptr) return Applied::Ignored;
        take_level(static_cast<itch::Side>(s->side), s->price, s->shares);
        erase(s);
        return Applied::Yes;
    }

    Applied on(const itch::OrderReplace& m) {
        Slot* s = find(m.original_order_ref);
        if (s == nullptr) return Applied::Ignored;
        const bool taken = m.new_order_ref != m.original_order_ref && find(m.new_order_ref) != nullptr;
        if (m.shares == 0 || taken) return Applied::Rejected;
        const auto side = static_cast<itch::Side>(s->side);
        take_level(side, s->price, s->shares);
        erase(s);
        insert(m.new_order_ref, side, m.price, m.shares);
        add_level(side, m.price, m.shares);
        return Applied::Yes;
    }

    std::uint16_t locate_;
    std::vector<Level> bids_;  // ascending price, best last
    std::vector<Level> asks_;  // descending price, best last
    std::vector<Slot> table_;
    std::size_t count_ = 0;
};

}  // namespace rob
