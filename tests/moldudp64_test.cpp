// Tests for the MoldUDP64 packets. The expected packets are written byte by byte from
// the offsets in the Nasdaq specification, not with the header's own helpers.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

#include "rob/moldudp64.hpp"
#include "synthetic_feed.hpp"

namespace {

int failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

using namespace rob;
using Buffer = std::vector<std::uint8_t>;

constexpr mold::Session kSession{'S', 'E', 'S', 'S', 'I', 'O', 'N', '0', '0', '1'};

// Session "SESSION001", Sequence Number 0x0102030405060708 and the given count.
Buffer header(std::uint8_t count_high, std::uint8_t count_low) {
    return {'S', 'E', 'S', 'S', 'I', 'O', 'N', '0', '0', '1', 1, 2, 3, 4, 5, 6, 7, 8, count_high, count_low};
}

constexpr std::uint64_t kSequence = 0x0102030405060708ULL;

Buffer joined(Buffer a, const Buffer& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

std::vector<Buffer> messages_of(mold::Bytes blocks) {
    std::vector<Buffer> out;
    itch::FrameReader reader(blocks);
    mold::Bytes m;
    while (reader.next(m) == itch::FrameReader::Next::Frame) out.emplace_back(m.begin(), m.end());
    return out;
}

void test_no_message() {
    const Buffer beat = header(0, 0);
    const auto h = mold::parse_packet(beat);
    CHECK(h.status == mold::Status::Ok);
    CHECK(h.packet.header.session == kSession);
    CHECK(h.packet.header.sequence == kSequence);
    CHECK(h.packet.heartbeat() && !h.packet.end_of_session());
    CHECK(h.packet.messages() == 0);
    CHECK(h.packet.next_sequence() == kSequence);
    CHECK(mold::heartbeat(kSession, kSequence) == beat);

    const Buffer end = header(0xFF, 0xFF);
    const auto e = mold::parse_packet(end);
    CHECK(e.status == mold::Status::Ok);
    CHECK(e.packet.end_of_session() && !e.packet.heartbeat());
    CHECK(e.packet.messages() == 0);
    CHECK(e.packet.next_sequence() == kSequence);
    CHECK(mold::end_of_session(kSession, kSequence) == end);
}

void test_one_message() {
    const Buffer wire = joined(header(0, 1), {0, 3, 'a', 'b', 'c'});
    const auto p = mold::parse_packet(wire);
    CHECK(p.status == mold::Status::Ok);
    CHECK(p.packet.header.session == kSession);
    CHECK(p.packet.header.sequence == kSequence);
    CHECK(p.packet.header.count == 1 && p.packet.messages() == 1);
    CHECK(p.packet.next_sequence() == kSequence + 1);
    CHECK((messages_of(p.packet.blocks) == std::vector<Buffer>{{'a', 'b', 'c'}}));

    mold::PacketBuilder builder(kSession, kSequence);
    CHECK(builder.empty());
    CHECK(builder.add(Buffer{'a', 'b', 'c'}));
    CHECK(builder.finish() == wire);
    CHECK(builder.empty() && builder.next_sequence() == kSequence + 1);
}

void test_many_messages() {
    // Three messages, the middle one of length zero.
    const Buffer wire = joined(header(0, 3), {0, 1, 'x', 0, 0, 0, 2, 'y', 'z'});
    const auto p = mold::parse_packet(wire);
    CHECK(p.status == mold::Status::Ok);
    CHECK(p.packet.messages() == 3);
    CHECK(p.packet.next_sequence() == kSequence + 3);
    CHECK((messages_of(p.packet.blocks) == std::vector<Buffer>{{'x'}, {}, {'y', 'z'}}));

    mold::PacketBuilder builder(kSession, kSequence);
    CHECK(builder.add(Buffer{'x'}));
    CHECK(builder.add(Buffer{}));
    CHECK(builder.add(Buffer{'y', 'z'}));
    CHECK(builder.next_sequence() == kSequence + 3);
    CHECK(builder.finish() == wire);

    // The next packet carries on from the last number.
    CHECK(builder.add(Buffer{'w'}));
    const Buffer next = builder.finish();
    const auto q = mold::parse_packet(next);
    CHECK(q.status == mold::Status::Ok && q.packet.header.sequence == kSequence + 3);
}

void test_request() {
    const Buffer wire = header(0x12, 0x34);
    const mold::Header request{kSession, kSequence, 0x1234};
    CHECK(mold::encode_request(request) == wire);
    const auto read = mold::parse_request(wire);
    CHECK(read.has_value() && *read == request);
    CHECK(!mold::parse_request(mold::Bytes(wire).first(19)).has_value());
    CHECK(!mold::parse_request(joined(wire, {0})).has_value());
}

void test_refused() {
    auto status = [](const Buffer& b) { return mold::parse_packet(b).status; };
    CHECK(status({}) == mold::Status::TooShort);
    CHECK(status(Buffer(19, 0)) == mold::Status::TooShort);
    CHECK(status(header(0, 1)) == mold::Status::TruncatedBlock);
    CHECK(status(joined(header(0, 1), {0})) == mold::Status::TruncatedBlock);
    CHECK(status(joined(header(0, 1), {0, 3, 'a', 'b'})) == mold::Status::TruncatedBlock);
    CHECK(status(joined(header(0, 2), {0, 1, 'a'})) == mold::Status::TruncatedBlock);
    CHECK(status(joined(header(0, 1), {0, 1, 'a', 0})) == mold::Status::TrailingBytes);
    CHECK(status(joined(header(0, 0), {0, 0})) == mold::Status::TrailingBytes);
    CHECK(status(joined(header(0xFF, 0xFF), {0})) == mold::Status::TrailingBytes);

    const std::uint64_t last = std::numeric_limits<std::uint64_t>::max();
    mold::PacketBuilder over(kSession, last);
    CHECK(over.add(Buffer{}));
    CHECK(status(over.finish()) == mold::Status::SequenceOverflow);
    mold::PacketBuilder under(kSession, last - 1);
    CHECK(under.add(Buffer{}));
    CHECK(status(under.finish()) == mold::Status::Ok);
    CHECK(status(mold::heartbeat(kSession, last)) == mold::Status::Ok);
}

void test_limits() {
    // A header, a two byte length and ten bytes of data make 32.
    mold::PacketBuilder exact(kSession, 1, 32);
    CHECK(exact.add(Buffer(10, 'm')));
    CHECK(!exact.add(Buffer{}));
    CHECK(exact.finish().size() == 32);
    CHECK(!exact.add(Buffer(11, 'm')));
    CHECK(exact.empty());

    // The count may not reach the value that marks the end of a session.
    mold::PacketBuilder full(kSession, 1, 200000);
    std::uint32_t added = 0;
    while (added < 70000 && full.add(Buffer{})) ++added;
    CHECK(added == 65534);
    const Buffer wire = full.finish();
    const auto p = mold::parse_packet(wire);
    CHECK(p.status == mold::Status::Ok && p.packet.messages() == 65534 && !p.packet.end_of_session());

    // A length that does not fit in two bytes.
    mold::PacketBuilder wide(kSession, 1, 200000);
    CHECK(!wide.add(Buffer(65536, 0)));
    CHECK(wide.add(Buffer(65535, 0)));
}

// Every message of a framed stream comes out of the packets in order with its bytes,
// whatever the packet size.
void test_packetize() {
    const Buffer stream = synthetic::Feed(5).make(5000);
    const std::vector<Buffer> wanted = messages_of(stream);
    CHECK(wanted.size() == 5000);

    for (const std::size_t max_packet : {62u, 100u, 1472u, 9000u}) {
        const auto packets = mold::packetize(stream, kSession, kSequence, max_packet);
        CHECK(packets.has_value());
        if (!packets) continue;
        Buffer blocks;
        std::uint64_t expected = kSequence;
        std::size_t previous_size = 0;
        for (const Buffer& packet : *packets) {
            CHECK(packet.size() <= max_packet);
            const auto p = mold::parse_packet(packet);
            CHECK(p.status == mold::Status::Ok && p.packet.messages() > 0);
            CHECK(p.packet.header.session == kSession);
            CHECK(p.packet.header.sequence == expected);
            // A packet is closed only when the next message does not fit in it.
            const std::size_t first_block = 2 + messages_of(p.packet.blocks).front().size();
            CHECK(previous_size == 0 || previous_size + first_block > max_packet);
            previous_size = packet.size();
            expected = p.packet.next_sequence();
            blocks.insert(blocks.end(), p.packet.blocks.begin(), p.packet.blocks.end());
        }
        CHECK(expected == kSequence + wanted.size());
        CHECK(blocks == stream);
    }

    CHECK(mold::packetize({}, kSession, 1).value().empty());
    // The longest synthetic message is 36 bytes, which needs a packet of 58.
    CHECK(!mold::packetize(stream, kSession, 1, 40).has_value());
    CHECK(!mold::packetize(mold::Bytes(stream).first(stream.size() - 1), kSession, 1).has_value());
}

}  // namespace

int main() {
    test_no_message();
    test_one_message();
    test_many_messages();
    test_request();
    test_refused();
    test_limits();
    test_packetize();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    std::puts("moldudp64: all checks passed");
    return EXIT_SUCCESS;
}
