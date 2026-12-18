// Types shared by the reference book and the fast book.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rob {

// One price level. Prices keep the four implied decimal places of the feed.
struct Level {
    std::uint32_t price = 0;
    std::uint64_t shares = 0;
    friend bool operator==(const Level&, const Level&) = default;
};

// The visible state of one instrument's book. Both sides are listed best first,
// so bids fall in price and asks rise.
struct Snapshot {
    std::vector<Level> bids;
    std::vector<Level> asks;
    std::size_t orders = 0;
    friend bool operator==(const Snapshot&, const Snapshot&) = default;
};

enum class Applied {
    Yes,       // the book changed
    Ignored,   // the message is not about this book: another instrument, an order
               // it does not hold, or a type the book does not model
    Rejected,  // the message is about this book but cannot be applied: a zero size,
               // a duplicate order reference, or more shares than the order has left
};

}  // namespace rob
