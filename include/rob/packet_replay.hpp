// Sends a framed ITCH stream as a MoldUDP64 session through seeded faults, lets the
// receiver recover from a rewind server, and applies what it hands on to both books.
// Time is counted in ticks and every fault comes from the seed, so a run through
// MemoryLink repeats exactly. Arrival times on a socket are not fixed by the seed.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "rob/mold_receiver.hpp"
#include "rob/replay.hpp"

namespace rob::mold {

// Chances in a thousand, drawn for every packet in either direction.
struct Faults {
    std::uint32_t drop = 0;
    std::uint32_t duplicate = 0;
    std::uint32_t delay = 0;      // a delayed packet can be overtaken by later ones
    std::uint32_t max_delay = 8;  // ticks, and 0 counts as 1
};

struct FaultCounts {
    std::uint64_t dropped = 0;
    std::uint64_t duplicated = 0;
    std::uint64_t delayed = 0;
};

// One direction of an unreliable network.
class LossyChannel {
public:
    LossyChannel(std::uint64_t seed, const Faults& faults)
        : state_(seed * 0x9E3779B97F4A7C15ULL + 1), faults_(faults) {}

    void push(const std::vector<std::uint8_t>& packet, std::uint64_t now) {
        if (below(1000) < faults_.drop) {
            ++counts_.dropped;
            return;
        }
        const bool twice = below(1000) < faults_.duplicate;
        if (twice) ++counts_.duplicated;
        for (int copy = 0; copy < (twice ? 2 : 1); ++copy) {
            std::uint64_t due = now;
            if (below(1000) < faults_.delay) {
                due += 1 + below(std::max(faults_.max_delay, 1u));
                ++counts_.delayed;
            }
            queue_.emplace(due, packet);
        }
    }

    template <typename Send>
    void deliver(std::uint64_t now, Send&& send) {
        while (!queue_.empty() && queue_.begin()->first <= now) {
            send(Bytes(queue_.begin()->second));
            queue_.erase(queue_.begin());
        }
    }

    const FaultCounts& counts() const { return counts_; }

private:
    // xorshift, so that a seed gives the same faults with every standard library.
    std::uint32_t below(std::uint32_t n) {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return static_cast<std::uint32_t>((state_ * 2685821657736338717ULL) >> 33) % n;
    }

    std::uint64_t state_;
    Faults faults_;
    std::multimap<std::uint64_t, std::vector<std::uint8_t>> queue_;
    FaultCounts counts_;
};

// Carries datagrams between the two ends inside one process. UdpLink in
// udp_loopback.hpp has the same four functions.
class MemoryLink {
public:
    void send_to_client(Bytes b) { down_.emplace_back(b.begin(), b.end()); }
    void send_to_server(Bytes b) { up_.emplace_back(b.begin(), b.end()); }
    template <typename Sink>
    void receive_at_client(Sink&& sink) { drain(down_, sink); }
    template <typename Sink>
    void receive_at_server(Sink&& sink) { drain(up_, sink); }

private:
    template <typename Sink>
    static void drain(std::deque<std::vector<std::uint8_t>>& queue, Sink& sink) {
        for (; !queue.empty(); queue.pop_front()) sink(Bytes(queue.front()));
    }

    std::deque<std::vector<std::uint8_t>> down_, up_;
};

struct PacketReplayOptions {
    Session session{'R', 'E', 'P', 'L', 'A', 'Y', '0', '0', '0', '1'};
    std::uint64_t first_sequence = 1;
    std::size_t max_packet = kDefaultMaxPacket;
    std::size_t rewind_max_packet = kDefaultMaxPacket;  // the server cuts its replies to its own size
    std::size_t buffer_bytes = kDefaultBufferBytes;
    std::uint64_t retry_after = kDefaultRetryAfter;
    std::uint64_t heartbeat_every = 16;  // data packets for each heartbeat, 0 for none
    Faults faults;
    std::uint64_t seed = 1;
    // A second line carries the same data, heartbeat and end of session packets with
    // faults of its own, and one receiver reads both. Replies use the first line.
    bool second_line = false;
    Faults second_faults;
    std::uint64_t request_delay = 0;  // ticks a number is missing before it is asked for
};

struct PacketReplayResult {
    ReplayResult book;  // what replay_one_thread fills, from the messages handed on
    ReceiverCounts receiver;
    FaultCounts downstream;  // data, heartbeats, end of session and replies
    FaultCounts second;      // the second line, all zero without one
    FaultCounts requests;
    std::uint64_t data_packets = 0;
    std::uint64_t retransmitted = 0;  // reply packets the server sent
    bool complete = false;
};

// Empty when the stream ends inside a frame, a message fits in no packet or the
// sequence numbers would not fit in 64 bits. A run
// that does not finish within its tick limit comes back with complete false.
template <typename Link>
std::optional<PacketReplayResult> replay_through_packets(Bytes framed, std::uint16_t locate,
                                                         const PacketReplayOptions& options, Link& link) {
    const auto packets = packetize(framed, options.session, options.first_sequence, options.max_packet);
    const auto server = RewindServer::make(framed, options.session, options.first_sequence, options.rewind_max_packet);
    if (!packets || !server) return std::nullopt;

    PacketReplayResult result;
    result.data_packets = packets->size();
    Receiver receiver(options.session, options.first_sequence, options.buffer_bytes, options.retry_after,
                      options.request_delay);
    LossyChannel down(options.seed * 2, options.faults);
    // A seed scrambled so that its draws do not follow those of the other channels.
    LossyChannel second((options.seed * 2) ^ 0x5851F42D4C957F2DULL, options.second_faults);
    LossyChannel up(options.seed * 2 + 1, options.faults);
    rob::detail::ComparedBooks books(locate);
    const auto apply = [&](Bytes message) {
        const auto parsed = itch::parse_message(message);
        if (parsed.status == itch::Status::Ok) books.apply(parsed.message, result.book);
        else ++result.book.parse_errors;
    };

    std::size_t next = 0;
    std::uint64_t next_sequence = options.first_sequence;
    const std::uint64_t ticks = 100 * static_cast<std::uint64_t>(packets->size()) + 100000;
    const auto publish = [&](const std::vector<std::uint8_t>& packet, std::uint64_t now) {
        down.push(packet, now);
        if (options.second_line) second.push(packet, now);
    };
    for (std::uint64_t now = 0; now < ticks && !receiver.complete() && !receiver.wrong_session(); ++now) {
        if (next < packets->size()) {
            const std::vector<std::uint8_t>& packet = (*packets)[next++];
            next_sequence = parse_packet(packet).packet.next_sequence();
            publish(packet, now);
            if (options.heartbeat_every != 0 && next % options.heartbeat_every == 0) publish(heartbeat(options.session, next_sequence), now);
        } else {
            publish(end_of_session(options.session, next_sequence), now);
        }
        down.deliver(now, [&](Bytes b) { link.send_to_client(b); });
        second.deliver(now, [&](Bytes b) { link.send_to_client(b); });
        link.receive_at_client([&](Bytes b) { receiver.receive(b, apply); });
        if (const auto request = receiver.poll(now)) up.push(encode_request(*request), now);
        up.deliver(now, [&](Bytes b) { link.send_to_server(b); });
        link.receive_at_server([&](Bytes b) {
            if (const auto reply = server->reply(b)) {
                ++result.retransmitted;
                down.push(*reply, now);  // delivered on a later tick
            }
        });
    }

    result.complete = receiver.complete();
    result.receiver = receiver.counts();
    result.downstream = down.counts();
    result.second = second.counts();
    result.requests = up.counts();
    return result;
}

}  // namespace rob::mold
