// Tests for the ITCH 5.0 parser. The test messages are built byte by byte from the
// offsets in the Nasdaq specification, not with the parser's own helpers.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "rob/itch.hpp"

namespace {

int failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

using Bytes = std::vector<std::uint8_t>;

void put(Bytes& b, std::size_t offset, std::uint64_t value, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) b[offset + i] = static_cast<std::uint8_t>(value >> (8 * (n - 1 - i)));
}

Bytes with_header(char type, std::size_t length) {
    Bytes b(length, 0);
    b[0] = static_cast<std::uint8_t>(type);
    put(b, 1, 0x1234, 2);                 // stock locate
    put(b, 3, 0x5678, 2);                 // tracking number
    put(b, 5, 0x0102030405FFULL, 6);      // timestamp
    return b;
}

void check_header(const rob::itch::Header& h) {
    CHECK(h.stock_locate == 0x1234);
    CHECK(h.tracking_number == 0x5678);
    CHECK(h.timestamp_ns == 0x0102030405FFULL);
}

Bytes add_order(char type, char side) {
    Bytes b = with_header(type, type == 'F' ? 40 : 36);
    put(b, 11, 0x1122334455667788ULL, 8);
    b[19] = static_cast<std::uint8_t>(side);
    put(b, 20, 300, 4);
    const char stock[8] = {'A', 'A', 'P', 'L', ' ', ' ', ' ', ' '};
    for (int i = 0; i < 8; ++i) b[24 + i] = static_cast<std::uint8_t>(stock[i]);
    put(b, 32, 1234500, 4);  // 123.4500
    if (type == 'F') {
        const char mpid[4] = {'G', 'S', 'C', 'O'};
        for (int i = 0; i < 4; ++i) b[36 + i] = static_cast<std::uint8_t>(mpid[i]);
    }
    return b;
}

void test_add_order() {
    using namespace rob::itch;
    {
        auto r = parse_message(add_order('A', 'B'));
        CHECK(r.status == Status::Ok);
        const auto* m = std::get_if<AddOrder>(&r.message);
        CHECK(m != nullptr);
        if (m) {
            check_header(m->header);
            CHECK(m->order_ref == 0x1122334455667788ULL);
            CHECK(m->side == Side::Buy);
            CHECK(m->shares == 300);
            CHECK(std::string(m->stock.data(), 8) == "AAPL    ");
            CHECK(m->price == 1234500);
            CHECK(!m->has_attribution);
        }
    }
    {
        auto r = parse_message(add_order('F', 'S'));
        CHECK(r.status == Status::Ok);
        const auto* m = std::get_if<AddOrder>(&r.message);
        CHECK(m != nullptr);
        if (m) {
            check_header(m->header);
            CHECK(m->order_ref == 0x1122334455667788ULL);
            CHECK(m->shares == 300);
            CHECK(std::string(m->stock.data(), 8) == "AAPL    ");
            CHECK(m->price == 1234500);
            CHECK(m->side == Side::Sell);
            CHECK(m->has_attribution);
            CHECK(std::string(m->attribution.data(), 4) == "GSCO");
        }
    }
    CHECK(parse_message(add_order('A', 'X')).status == Status::BadField);
    Bytes short_add = add_order('A', 'B');
    short_add.pop_back();
    CHECK(parse_message(short_add).status == Status::BadLength);
    Bytes long_add = add_order('A', 'B');
    long_add.push_back(0);
    CHECK(parse_message(long_add).status == Status::BadLength);
    Bytes short_f = add_order('A', 'B');  // an 'A' length with an 'F' type
    short_f[0] = 'F';
    CHECK(parse_message(short_f).status == Status::BadLength);
}

void test_executed() {
    using namespace rob::itch;
    Bytes b = with_header('E', 31);
    put(b, 11, 42, 8);
    put(b, 19, 100, 4);
    put(b, 23, 0xAABBCCDDEEFF0011ULL, 8);
    auto r = parse_message(b);
    CHECK(r.status == Status::Ok);
    const auto* m = std::get_if<OrderExecuted>(&r.message);
    CHECK(m != nullptr);
    if (m) {
        check_header(m->header);
        CHECK(m->order_ref == 42);
        CHECK(m->executed_shares == 100);
        CHECK(m->match_number == 0xAABBCCDDEEFF0011ULL);
    }
    b.pop_back();
    CHECK(parse_message(b).status == Status::BadLength);
}

void test_executed_with_price() {
    using namespace rob::itch;
    Bytes b = with_header('C', 36);
    put(b, 11, 42, 8);
    put(b, 19, 50, 4);
    put(b, 23, 7, 8);
    b[31] = 'Y';
    put(b, 32, 987600, 4);
    auto r = parse_message(b);
    CHECK(r.status == Status::Ok);
    const auto* m = std::get_if<OrderExecutedWithPrice>(&r.message);
    CHECK(m != nullptr);
    if (m) {
        check_header(m->header);
        CHECK(m->order_ref == 42);
        CHECK(m->executed_shares == 50);
        CHECK(m->match_number == 7);
        CHECK(m->printable);
        CHECK(m->price == 987600);
    }
    b[31] = 'N';
    const auto not_printable = parse_message(b);
    const auto* n = std::get_if<OrderExecutedWithPrice>(&not_printable.message);
    CHECK(n != nullptr && !n->printable);
    b[31] = '?';
    CHECK(parse_message(b).status == Status::BadField);
    b.pop_back();
    CHECK(parse_message(b).status == Status::BadLength);
}

void test_cancel_delete_replace() {
    using namespace rob::itch;
    {
        Bytes b = with_header('X', 23);
        put(b, 11, 9, 8);
        put(b, 19, 25, 4);
        auto r = parse_message(b);
        CHECK(r.status == Status::Ok);
        const auto* m = std::get_if<OrderCancel>(&r.message);
        CHECK(m != nullptr);
        if (m) {
            check_header(m->header);
            CHECK(m->order_ref == 9);
            CHECK(m->canceled_shares == 25);
        }
        b.push_back(0);
        CHECK(parse_message(b).status == Status::BadLength);
    }
    {
        Bytes b = with_header('D', 19);
        put(b, 11, 0xFFFFFFFFFFFFFFFFULL, 8);
        auto r = parse_message(b);
        CHECK(r.status == Status::Ok);
        const auto* m = std::get_if<OrderDelete>(&r.message);
        CHECK(m != nullptr);
        if (m) {
            check_header(m->header);
            CHECK(m->order_ref == 0xFFFFFFFFFFFFFFFFULL);
        }
        b.pop_back();
        CHECK(parse_message(b).status == Status::BadLength);
    }
    {
        Bytes b = with_header('U', 35);
        put(b, 11, 1, 8);
        put(b, 19, 2, 8);
        put(b, 27, 75, 4);
        put(b, 31, 2000000000, 4);
        auto r = parse_message(b);
        CHECK(r.status == Status::Ok);
        const auto* m = std::get_if<OrderReplace>(&r.message);
        CHECK(m != nullptr);
        if (m) {
            check_header(m->header);
            CHECK(m->original_order_ref == 1);
            CHECK(m->new_order_ref == 2);
            CHECK(m->shares == 75);
            CHECK(m->price == 2000000000U);  // 200,000.0000, the maximum price in the specification
        }
        b.pop_back();
        CHECK(parse_message(b).status == Status::BadLength);
    }
}

void test_other_and_empty() {
    using namespace rob::itch;
    Bytes sys = with_header('S', 12);  // System Event, not modeled
    auto r = parse_message(sys);
    CHECK(r.status == Status::Ok);
    const auto* o = std::get_if<Other>(&r.message);
    CHECK(o != nullptr && o->type == 'S');
    CHECK(parse_message(Bytes{}).status == Status::Empty);
    Bytes unknown = with_header('Z', 20);
    const auto z = parse_message(unknown);
    CHECK(z.status == Status::Ok);
    const auto* zo = std::get_if<Other>(&z.message);
    CHECK(zo != nullptr && zo->type == 'Z');
}

void test_frames() {
    using namespace rob::itch;
    Bytes stream;
    auto append = [&](const Bytes& m) {
        stream.push_back(static_cast<std::uint8_t>(m.size() >> 8));
        stream.push_back(static_cast<std::uint8_t>(m.size() & 0xFF));
        stream.insert(stream.end(), m.begin(), m.end());
    };
    append(add_order('A', 'B'));
    append(with_header('D', 19));
    append(with_header('S', 12));

    FrameReader reader(stream);
    std::span<const std::uint8_t> frame;
    std::string types;
    while (reader.next(frame) == FrameReader::Next::Frame) {
        types.push_back(static_cast<char>(frame[0]));
    }
    CHECK(types == "ADS");

    FrameReader again(stream);
    int frames = 0;
    FrameReader::Next last{};
    while ((last = again.next(frame)) == FrameReader::Next::Frame) ++frames;
    CHECK(frames == 3);
    CHECK(last == FrameReader::Next::End);

    // Cut the stream inside the last message body.
    Bytes cut(stream.begin(), stream.end() - 1);
    FrameReader trunc(cut);
    int count = 0;
    while ((last = trunc.next(frame)) == FrameReader::Next::Frame) ++count;
    CHECK(count == 2);
    CHECK(last == FrameReader::Next::Truncated);

    // Cut the stream inside a length prefix.
    Bytes half(stream.begin(), stream.end());
    half.push_back(0);
    FrameReader prefix(half);
    while ((last = prefix.next(frame)) == FrameReader::Next::Frame) {}
    CHECK(last == FrameReader::Next::Truncated);
}

}  // namespace

int main() {
    test_add_order();
    test_executed();
    test_executed_with_price();
    test_cancel_delete_replace();
    test_other_and_empty();
    test_frames();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    std::puts("itch parser: all checks passed");
    return EXIT_SUCCESS;
}
