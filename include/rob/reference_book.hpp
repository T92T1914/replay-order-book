// The plain book. Price levels sit in a std::map and live orders in another one.
// It is slow on purpose and meant to be easy to read, so the fast book has
// something simple to be checked against.
#pragma once

#include <functional>
#include <map>
#include <type_traits>
#include <variant>

#include "rob/book.hpp"
#include "rob/itch.hpp"

namespace rob {

class ReferenceBook {
public:
    // The book holds one instrument, picked by its stock locate code.
    explicit ReferenceBook(std::uint16_t stock_locate) : locate_(stock_locate) {}

    Applied apply(const itch::Message& m) {
        return std::visit([this](const auto& x) { return on(x); }, m);
    }

    Snapshot snapshot() const {
        Snapshot s;
        s.orders = orders_.size();
        for (const auto& [price, shares] : bids_) s.bids.push_back({price, shares});
        for (const auto& [price, shares] : asks_) s.asks.push_back({price, shares});
        return s;
    }

private:
    struct Order {
        itch::Side side;
        std::uint32_t price;
        std::uint32_t shares;
    };

    void add_level(itch::Side side, std::uint32_t price, std::uint32_t shares) {
        if (side == itch::Side::Buy) bids_[price] += shares;
        else asks_[price] += shares;
    }

    void remove_from_level(const Order& o, std::uint32_t shares) {
        if (o.side == itch::Side::Buy) take(bids_, o.price, shares);
        else take(asks_, o.price, shares);
    }

    template <typename Map>
    static void take(Map& levels, std::uint32_t price, std::uint32_t shares) {
        auto it = levels.find(price);
        it->second -= shares;
        if (it->second == 0) levels.erase(it);
    }

    Applied reduce(std::uint64_t ref, std::uint32_t shares) {
        auto it = orders_.find(ref);
        if (it == orders_.end()) return Applied::Ignored;
        if (shares == 0 || shares > it->second.shares) return Applied::Rejected;
        remove_from_level(it->second, shares);
        it->second.shares -= shares;
        if (it->second.shares == 0) orders_.erase(it);
        return Applied::Yes;
    }

    Applied on(const itch::AddOrder& m) {
        if (m.header.stock_locate != locate_) return Applied::Ignored;
        if (m.shares == 0 || orders_.contains(m.order_ref)) return Applied::Rejected;
        orders_[m.order_ref] = {m.side, m.price, m.shares};
        add_level(m.side, m.price, m.shares);
        return Applied::Yes;
    }

    Applied on(const itch::OrderExecuted& m) { return reduce(m.order_ref, m.executed_shares); }
    Applied on(const itch::OrderExecutedWithPrice& m) { return reduce(m.order_ref, m.executed_shares); }
    Applied on(const itch::OrderCancel& m) { return reduce(m.order_ref, m.canceled_shares); }

    Applied on(const itch::OrderDelete& m) {
        auto it = orders_.find(m.order_ref);
        if (it == orders_.end()) return Applied::Ignored;
        remove_from_level(it->second, it->second.shares);
        orders_.erase(it);
        return Applied::Yes;
    }

    Applied on(const itch::OrderReplace& m) {
        auto it = orders_.find(m.original_order_ref);
        if (it == orders_.end()) return Applied::Ignored;
        const bool taken = m.new_order_ref != m.original_order_ref && orders_.contains(m.new_order_ref);
        if (m.shares == 0 || taken) return Applied::Rejected;
        const itch::Side side = it->second.side;
        remove_from_level(it->second, it->second.shares);
        orders_.erase(it);
        orders_[m.new_order_ref] = {side, m.price, m.shares};
        add_level(side, m.price, m.shares);
        return Applied::Yes;
    }

    Applied on(const itch::Other&) { return Applied::Ignored; }

    std::uint16_t locate_;
    std::map<std::uint32_t, std::uint64_t, std::greater<>> bids_;
    std::map<std::uint32_t, std::uint64_t> asks_;
    std::map<std::uint64_t, Order> orders_;
};

}  // namespace rob
