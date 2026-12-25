// The receiving side of a MoldUDP64 session: it hands every message on once and in
// order, holds packets that arrive ahead of a gap, and says what to ask a re request
// server for. docs/packet-path.md lists each case and the test that covers it.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "rob/moldudp64.hpp"

namespace rob::mold {

// The most bytes of packets the receiver holds while a gap is open.
inline constexpr std::size_t kDefaultBufferBytes = 1 << 20;

// Time is whatever unit the caller counts in. A request that brought no progress is
// sent again after this much of it.
inline constexpr std::uint64_t kDefaultRetryAfter = 8;

struct ReceiverCounts {
    std::uint64_t refused = 0;      // packets parse_packet did not accept
    std::uint64_t duplicates = 0;   // data packets that brought nothing new
    std::uint64_t overlaps = 0;     // packets applied only from their middle on
    std::uint64_t held = 0;         // packets stored behind a gap
    std::uint64_t discarded = 0;    // packets dropped because the buffer was full
    std::uint64_t gaps = 0;         // times the receiver went from complete to missing
    std::uint64_t requests = 0;
    std::uint64_t repeats = 0;      // requests sent again because nothing came of them
    std::size_t max_held_bytes = 0;
};

class Receiver {
public:
    Receiver(const Session& session, std::uint64_t first_sequence,
             std::size_t buffer_bytes = kDefaultBufferBytes, std::uint64_t retry_after = kDefaultRetryAfter,
             std::uint64_t request_delay = 0)
        : session_(session), expected_(first_sequence), known_(first_sequence),
          buffer_bytes_(buffer_bytes), retry_after_(retry_after), request_delay_(request_delay) {}

    // Takes one UDP payload. Calls `sink` with each message that is now next in order.
    template <typename Sink>
    void receive(Bytes datagram, Sink&& sink) {
        if (wrong_session_) return;
        const ParsedPacket parsed = parse_packet(datagram);
        if (parsed.status != Status::Ok) {
            ++counts_.refused;
            return;
        }
        const Packet& packet = parsed.packet;
        if (packet.header.session != session_) {
            wrong_session_ = true;
            return;
        }
        const bool had_gap = missing();
        known_ = std::max(known_, packet.next_sequence());
        // An end of session packet that names a number already passed is stale.
        if (packet.end_of_session() && packet.header.sequence >= expected_) end_ = packet.header.sequence;
        if (packet.messages() != 0) take(datagram, packet, sink);
        if (!had_gap && missing()) ++counts_.gaps;
    }

    // The request to send now, if any. A number is first asked for once polls have
    // found it missing for `request_delay`, which gives a second feed line the time
    // to bring it, and asked for again when it has not come for `retry_after`.
    std::optional<Header> poll(std::uint64_t now) {
        if (wrong_session_ || !missing()) return std::nullopt;
        if (noticed_ != expected_) {
            noticed_ = expected_;
            noticed_at_ = now;
        }
        const bool same = asked_from_ == expected_;
        if (same && now - asked_at_ < retry_after_) return std::nullopt;
        if (!same && now - noticed_at_ < request_delay_) return std::nullopt;
        asked_from_ = expected_;
        asked_at_ = now;
        ++counts_.requests;
        if (same) ++counts_.repeats;
        // Up to the first held packet, or up to the last number any packet named.
        const std::uint64_t until = held_.empty() ? known_ : held_.begin()->first;
        const std::uint64_t wanted = std::min<std::uint64_t>(until - expected_, kMaxMessages);
        return Header{session_, expected_, static_cast<std::uint16_t>(wanted)};
    }

    std::uint64_t expected() const { return expected_; }
    bool missing() const { return expected_ < known_; }
    // True once an end of session packet has arrived and no named message is missing.
    bool complete() const { return !wrong_session_ && end_ && expected_ >= *end_ && !missing(); }
    bool wrong_session() const { return wrong_session_; }
    std::size_t held_bytes() const { return held_bytes_; }
    const ReceiverCounts& counts() const { return counts_; }

private:
    template <typename Sink>
    void take(Bytes datagram, const Packet& packet, Sink& sink) {
        const std::uint64_t first = packet.header.sequence;
        if (packet.next_sequence() <= expected_) {
            ++counts_.duplicates;
        } else if (first <= expected_) {
            apply(packet, sink);
            drain(sink);
        } else {
            hold(datagram, first, packet.messages());
        }
    }

    // The packet starts at or before the expected number and ends after it.
    template <typename Sink>
    void apply(const Packet& packet, Sink& sink) {
        std::uint64_t skip = expected_ - packet.header.sequence;
        if (skip != 0) ++counts_.overlaps;
        itch::FrameReader reader(packet.blocks);
        Bytes message;
        while (reader.next(message) == itch::FrameReader::Next::Frame) {
            if (skip != 0) {
                --skip;
                continue;
            }
            sink(message);
            ++expected_;
        }
    }

    // Of two packets that start at one number, the one with more messages is kept.
    void hold(Bytes datagram, std::uint64_t first, std::uint16_t messages) {
        const auto found = held_.find(first);
        std::size_t freed = 0;
        if (found != held_.end()) {
            if (parse_packet(found->second).packet.messages() >= messages) {
                ++counts_.duplicates;
                return;
            }
            freed = found->second.size();
        }
        if (held_bytes_ - freed + datagram.size() > buffer_bytes_) {
            ++counts_.discarded;
            return;
        }
        held_bytes_ = held_bytes_ - freed + datagram.size();
        held_[first].assign(datagram.begin(), datagram.end());
        ++counts_.held;
        counts_.max_held_bytes = std::max(counts_.max_held_bytes, held_bytes_);
    }

    template <typename Sink>
    void drain(Sink& sink) {
        while (!held_.empty() && held_.begin()->first <= expected_) {
            const auto node = held_.extract(held_.begin());
            held_bytes_ -= node.mapped().size();
            const Packet packet = parse_packet(node.mapped()).packet;
            if (packet.next_sequence() <= expected_) ++counts_.duplicates;
            else apply(packet, sink);
        }
    }

    Session session_;
    std::uint64_t expected_;
    std::uint64_t known_;  // the number after the last message any packet has named
    std::optional<std::uint64_t> end_;
    std::size_t buffer_bytes_;
    std::uint64_t retry_after_;
    std::uint64_t request_delay_;
    std::optional<std::uint64_t> noticed_;  // the missing number the last poll saw
    std::uint64_t noticed_at_ = 0;
    std::optional<std::uint64_t> asked_from_;
    std::uint64_t asked_at_ = 0;
    std::map<std::uint64_t, std::vector<std::uint8_t>> held_;
    std::size_t held_bytes_ = 0;
    bool wrong_session_ = false;
    ReceiverCounts counts_;
};

// Holds every message of a session and answers requests for them.
class RewindServer {
public:
    // Empty when `framed` ends inside a frame or its sequence numbers would not fit in
    // 64 bits. The server keeps views into `framed`, which has to outlive it.
    static std::optional<RewindServer> make(Bytes framed, const Session& session, std::uint64_t first_sequence,
                                            std::size_t max_packet = kDefaultMaxPacket) {
        RewindServer server(session, first_sequence, max_packet);
        itch::FrameReader reader(framed);
        Bytes message;
        itch::FrameReader::Next next;
        while ((next = reader.next(message)) == itch::FrameReader::Next::Frame) server.messages_.push_back(message);
        if (next == itch::FrameReader::Next::Truncated) return std::nullopt;
        if (server.messages_.size() > std::numeric_limits<std::uint64_t>::max() - first_sequence) return std::nullopt;
        return server;
    }

    // One packet with as many of the requested messages as fit whole. No reply to a
    // malformed request, another session, a count of zero or a number it does not hold.
    std::optional<std::vector<std::uint8_t>> reply(Bytes datagram) const {
        const auto request = parse_request(datagram);
        if (!request || request->session != session_ || request->sequence < first_) return std::nullopt;
        const std::uint64_t at = request->sequence - first_;
        if (at >= messages_.size()) return std::nullopt;
        PacketBuilder builder(session_, request->sequence, max_packet_);
        for (std::uint64_t i = 0; i < request->count && at + i < messages_.size(); ++i)
            if (!builder.add(messages_[static_cast<std::size_t>(at + i)])) break;
        if (builder.empty()) return std::nullopt;
        return builder.finish();
    }

private:
    RewindServer(const Session& session, std::uint64_t first, std::size_t max_packet)
        : session_(session), first_(first), max_packet_(max_packet) {}

    Session session_;
    std::uint64_t first_;
    std::size_t max_packet_;
    std::vector<Bytes> messages_;
};

}  // namespace rob::mold
