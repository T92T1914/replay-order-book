// Parser for the order book messages of Nasdaq TotalView-ITCH 5.0.
// Field offsets and lengths follow the Nasdaq specification, section 1.3 and 1.4.
// All integers on the wire are big endian. Prices are integers with four implied
// decimal places and are kept in that form.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>

namespace rob::itch {

enum class Side : char { Buy = 'B', Sell = 'S' };

struct Header {
    std::uint16_t stock_locate = 0;
    std::uint16_t tracking_number = 0;
    std::uint64_t timestamp_ns = 0;  // nanoseconds since midnight, 48 bits on the wire
};

// 'A' without attribution and 'F' with it.
struct AddOrder {
    Header header;
    std::uint64_t order_ref = 0;
    Side side = Side::Buy;
    std::uint32_t shares = 0;
    std::array<char, 8> stock{};
    std::uint32_t price = 0;
    bool has_attribution = false;
    std::array<char, 4> attribution{};
};

// 'E'
struct OrderExecuted {
    Header header;
    std::uint64_t order_ref = 0;
    std::uint32_t executed_shares = 0;
    std::uint64_t match_number = 0;
};

// 'C'
struct OrderExecutedWithPrice {
    Header header;
    std::uint64_t order_ref = 0;
    std::uint32_t executed_shares = 0;
    std::uint64_t match_number = 0;
    bool printable = false;
    std::uint32_t price = 0;
};

// 'X'
struct OrderCancel {
    Header header;
    std::uint64_t order_ref = 0;
    std::uint32_t canceled_shares = 0;
};

// 'D'
struct OrderDelete {
    Header header;
    std::uint64_t order_ref = 0;
};

// 'U'
struct OrderReplace {
    Header header;
    std::uint64_t original_order_ref = 0;
    std::uint64_t new_order_ref = 0;
    std::uint32_t shares = 0;
    std::uint32_t price = 0;
};

// A valid message of a type this parser does not model, such as a system event.
struct Other {
    char type = 0;
};

using Message = std::variant<AddOrder, OrderExecuted, OrderExecutedWithPrice, OrderCancel,
                             OrderDelete, OrderReplace, Other>;

enum class Status {
    Ok,
    Empty,        // no bytes at all
    BadLength,    // a modeled type with a length the specification does not allow
    BadField,     // a field holds a value the specification does not allow
};

struct ParseResult {
    Status status = Status::Ok;
    Message message;
};

namespace detail {

using Bytes = std::span<const std::uint8_t>;

constexpr std::uint64_t be(Bytes b, std::size_t offset, std::size_t n) {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < n; ++i) v = (v << 8) | b[offset + i];
    return v;
}

template <std::size_t N>
constexpr std::array<char, N> text(Bytes b, std::size_t offset) {
    std::array<char, N> out{};
    for (std::size_t i = 0; i < N; ++i) out[i] = static_cast<char>(b[offset + i]);
    return out;
}

constexpr Header header(Bytes b) {
    return Header{static_cast<std::uint16_t>(be(b, 1, 2)), static_cast<std::uint16_t>(be(b, 3, 2)),
                  be(b, 5, 6)};
}

constexpr bool side_of(std::uint8_t c, Side& side) {
    if (c == 'B') { side = Side::Buy; return true; }
    if (c == 'S') { side = Side::Sell; return true; }
    return false;
}

}  // namespace detail

// Total message lengths in bytes, without the two byte frame length.
inline constexpr std::size_t kAddOrderLength = 36;
inline constexpr std::size_t kAddOrderMpidLength = 40;
inline constexpr std::size_t kOrderExecutedLength = 31;
inline constexpr std::size_t kOrderExecutedWithPriceLength = 36;
inline constexpr std::size_t kOrderCancelLength = 23;
inline constexpr std::size_t kOrderDeleteLength = 19;
inline constexpr std::size_t kOrderReplaceLength = 35;

// Parses one message. The span holds exactly the message, without its frame length.
inline ParseResult parse_message(std::span<const std::uint8_t> b) {
    using namespace detail;
    if (b.empty()) return {Status::Empty, Other{}};
    const char type = static_cast<char>(b[0]);

    auto need = [&](std::size_t n) { return b.size() == n; };
    auto bad_length = [&] { return ParseResult{Status::BadLength, Other{type}}; };

    switch (type) {
        case 'A':
        case 'F': {
            const bool mpid = type == 'F';
            if (!need(mpid ? kAddOrderMpidLength : kAddOrderLength)) return bad_length();
            AddOrder m;
            m.header = header(b);
            m.order_ref = be(b, 11, 8);
            if (!side_of(b[19], m.side)) return {Status::BadField, Other{type}};
            m.shares = static_cast<std::uint32_t>(be(b, 20, 4));
            m.stock = text<8>(b, 24);
            m.price = static_cast<std::uint32_t>(be(b, 32, 4));
            m.has_attribution = mpid;
            if (mpid) m.attribution = text<4>(b, 36);
            return {Status::Ok, m};
        }
        case 'E': {
            if (!need(kOrderExecutedLength)) return bad_length();
            OrderExecuted m;
            m.header = header(b);
            m.order_ref = be(b, 11, 8);
            m.executed_shares = static_cast<std::uint32_t>(be(b, 19, 4));
            m.match_number = be(b, 23, 8);
            return {Status::Ok, m};
        }
        case 'C': {
            if (!need(kOrderExecutedWithPriceLength)) return bad_length();
            OrderExecutedWithPrice m;
            m.header = header(b);
            m.order_ref = be(b, 11, 8);
            m.executed_shares = static_cast<std::uint32_t>(be(b, 19, 4));
            m.match_number = be(b, 23, 8);
            if (b[31] != 'Y' && b[31] != 'N') return {Status::BadField, Other{type}};
            m.printable = b[31] == 'Y';
            m.price = static_cast<std::uint32_t>(be(b, 32, 4));
            return {Status::Ok, m};
        }
        case 'X': {
            if (!need(kOrderCancelLength)) return bad_length();
            OrderCancel m;
            m.header = header(b);
            m.order_ref = be(b, 11, 8);
            m.canceled_shares = static_cast<std::uint32_t>(be(b, 19, 4));
            return {Status::Ok, m};
        }
        case 'D': {
            if (!need(kOrderDeleteLength)) return bad_length();
            OrderDelete m;
            m.header = header(b);
            m.order_ref = be(b, 11, 8);
            return {Status::Ok, m};
        }
        case 'U': {
            if (!need(kOrderReplaceLength)) return bad_length();
            OrderReplace m;
            m.header = header(b);
            m.original_order_ref = be(b, 11, 8);
            m.new_order_ref = be(b, 19, 8);
            m.shares = static_cast<std::uint32_t>(be(b, 27, 4));
            m.price = static_cast<std::uint32_t>(be(b, 31, 4));
            return {Status::Ok, m};
        }
        default:
            return {Status::Ok, Other{type}};
    }
}

// Reads the frames of an ITCH file or buffer. Each frame is a two byte big endian
// length followed by that many bytes of message.
class FrameReader {
public:
    explicit constexpr FrameReader(std::span<const std::uint8_t> data) : data_(data) {}

    enum class Next { Frame, End, Truncated };

    // On Frame, sets `frame` to the message bytes. On Truncated, the buffer ends
    // inside a frame. A frame of length zero is returned as an empty span.
    constexpr Next next(std::span<const std::uint8_t>& frame) {
        if (pos_ == data_.size()) return Next::End;
        if (data_.size() - pos_ < 2) return Next::Truncated;
        const std::size_t len = (static_cast<std::size_t>(data_[pos_]) << 8) | data_[pos_ + 1];
        if (data_.size() - pos_ - 2 < len) return Next::Truncated;
        frame = data_.subspan(pos_ + 2, len);
        pos_ += 2 + len;
        return Next::Frame;
    }

private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
};

}  // namespace rob::itch
