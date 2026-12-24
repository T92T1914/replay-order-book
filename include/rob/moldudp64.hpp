// MoldUDP64 packets, after the Nasdaq MoldUDP64 Protocol Specification, version 1.00.
// docs/packet-path.md lists the fields and the choices made where the specification
// states no rule. All integers on the wire are big endian.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "rob/itch.hpp"

namespace rob::mold {

using Bytes = std::span<const std::uint8_t>;
using Session = std::array<char, 10>;

// The downstream header and the request packet share one layout.
inline constexpr std::size_t kHeaderLength = 20;

// Message Count values that do not count messages.
inline constexpr std::uint16_t kHeartbeat = 0;
inline constexpr std::uint16_t kEndOfSession = 0xFFFF;
inline constexpr std::uint16_t kMaxMessages = kEndOfSession - 1;

// The UDP payload that fits the 1500 byte Ethernet MTU over IPv4 without options.
inline constexpr std::size_t kDefaultMaxPacket = 1472;

struct Header {
    Session session{};
    std::uint64_t sequence = 0;
    std::uint16_t count = 0;

    friend bool operator==(const Header&, const Header&) = default;
};

enum class Status {
    Ok,
    TooShort,          // fewer bytes than a header
    TruncatedBlock,    // a message block runs past the end of the packet
    TrailingBytes,     // bytes remain after what the header announces
    SequenceOverflow,  // the number after the last message does not fit in 64 bits
};

struct Packet {
    Header header;
    Bytes blocks;  // the message blocks, readable with itch::FrameReader

    bool heartbeat() const { return header.count == kHeartbeat; }
    bool end_of_session() const { return header.count == kEndOfSession; }
    std::uint16_t messages() const { return end_of_session() ? std::uint16_t{0} : header.count; }
    // The number that follows the last message. A heartbeat and an end of session
    // packet carry it as their own Sequence Number.
    std::uint64_t next_sequence() const { return header.sequence + messages(); }
};

struct ParsedPacket {
    Status status = Status::Ok;
    Packet packet;  // filled only when status is Ok
};

namespace detail {

inline Header read_header(Bytes b) {
    return Header{itch::detail::text<10>(b, 0), itch::detail::be(b, 10, 8),
                  static_cast<std::uint16_t>(itch::detail::be(b, 18, 2))};
}

inline void append(std::vector<std::uint8_t>& out, std::uint64_t value, std::size_t n) {
    for (std::size_t i = n; i-- > 0;) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

inline std::vector<std::uint8_t> header_bytes(const Header& h) {
    std::vector<std::uint8_t> out;
    out.reserve(kHeaderLength);
    for (const char c : h.session) out.push_back(static_cast<std::uint8_t>(c));
    append(out, h.sequence, 8);
    append(out, h.count, 2);
    return out;
}

}  // namespace detail

// The span holds exactly one UDP payload. The returned blocks point into it.
inline ParsedPacket parse_packet(Bytes b) {
    if (b.size() < kHeaderLength) return {Status::TooShort, {}};
    const Packet packet{detail::read_header(b), b.subspan(kHeaderLength)};
    if (packet.header.sequence > std::numeric_limits<std::uint64_t>::max() - packet.messages())
        return {Status::SequenceOverflow, {}};

    itch::FrameReader reader(packet.blocks);
    Bytes message;
    std::size_t used = 0;
    for (std::uint16_t i = 0; i < packet.messages(); ++i) {
        if (reader.next(message) != itch::FrameReader::Next::Frame) return {Status::TruncatedBlock, {}};
        used += 2 + message.size();
    }
    if (used != packet.blocks.size()) return {Status::TrailingBytes, {}};
    return {Status::Ok, packet};
}

// A request has the layout of a header. Its count is the number of messages wanted.
inline std::vector<std::uint8_t> encode_request(const Header& request) { return detail::header_bytes(request); }

inline std::optional<Header> parse_request(Bytes b) {
    if (b.size() != kHeaderLength) return std::nullopt;
    return detail::read_header(b);
}

inline std::vector<std::uint8_t> heartbeat(const Session& session, std::uint64_t next_sequence) {
    return detail::header_bytes({session, next_sequence, kHeartbeat});
}

inline std::vector<std::uint8_t> end_of_session(const Session& session, std::uint64_t next_sequence) {
    return detail::header_bytes({session, next_sequence, kEndOfSession});
}

// Fills one data packet at a time. Sequence numbers run on from packet to packet. The
// builder does not guard the top of the 64 bit range, and parse_packet refuses a
// packet that reaches it.
class PacketBuilder {
public:
    PacketBuilder(const Session& session, std::uint64_t first_sequence,
                  std::size_t max_packet = kDefaultMaxPacket)
        : header_{session, first_sequence, 0}, max_packet_(max_packet) {}

    // False when the message does not fit in the packet being filled. If the builder
    // is empty, the message fits in no packet of this size.
    bool add(Bytes message) {
        const std::size_t size = bytes_.empty() ? kHeaderLength : bytes_.size();
        if (header_.count == kMaxMessages || message.size() > 0xFFFF || size + 2 + message.size() > max_packet_)
            return false;
        if (bytes_.empty()) bytes_ = detail::header_bytes(header_);
        detail::append(bytes_, message.size(), 2);
        bytes_.insert(bytes_.end(), message.begin(), message.end());
        ++header_.count;
        return true;
    }

    bool empty() const { return header_.count == 0; }
    std::uint64_t next_sequence() const { return header_.sequence + header_.count; }

    // Returns the packet and starts the next one. Call it only when not empty.
    std::vector<std::uint8_t> finish() {
        bytes_[18] = static_cast<std::uint8_t>(header_.count >> 8);
        bytes_[19] = static_cast<std::uint8_t>(header_.count);
        header_.sequence = next_sequence();
        header_.count = 0;
        return std::exchange(bytes_, {});
    }

private:
    Header header_;
    std::size_t max_packet_;
    std::vector<std::uint8_t> bytes_;
};

// Puts every message of a framed stream, such as an ITCH slice, into data packets in
// order. Empty when the stream ends inside a frame or a message fits in no packet.
inline std::optional<std::vector<std::vector<std::uint8_t>>> packetize(
    Bytes framed, const Session& session, std::uint64_t first_sequence,
    std::size_t max_packet = kDefaultMaxPacket) {
    std::vector<std::vector<std::uint8_t>> packets;
    PacketBuilder builder(session, first_sequence, max_packet);
    itch::FrameReader reader(framed);
    Bytes message;
    itch::FrameReader::Next next;
    while ((next = reader.next(message)) == itch::FrameReader::Next::Frame) {
        if (builder.add(message)) continue;
        if (builder.empty()) return std::nullopt;
        packets.push_back(builder.finish());
        if (!builder.add(message)) return std::nullopt;
    }
    if (next == itch::FrameReader::Next::Truncated) return std::nullopt;
    if (!builder.empty()) packets.push_back(builder.finish());
    return packets;
}

}  // namespace rob::mold
