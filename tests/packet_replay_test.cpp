// Tests for the MoldUDP64 receiver, the rewind server and the whole packet path.
// Every case in the gap table of docs/packet-path.md has a test here.
//
//   packet_replay_test                      every test
//   packet_replay_test seeds                only the seeded replays, for the planted faults
//   packet_replay_test day <slice> <locate> [seed]
//                                           one and two lines on a file, run by hand
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <vector>

#include "rob/packet_replay.hpp"
#include "rob/udp_loopback.hpp"
#include "packet_day.hpp"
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

// A data packet in which the message with sequence number n is the one byte n.
Buffer data(std::uint64_t first, std::uint16_t count) {
    mold::PacketBuilder builder(kSession, first);
    for (std::uint16_t i = 0; i < count; ++i) builder.add(Buffer{static_cast<std::uint8_t>(first + i)});
    return builder.finish();
}

// A receiver that expects number 1, and the numbers of the messages it handed on.
struct Client {
    mold::Receiver receiver;
    Buffer got;

    explicit Client(std::size_t buffer_bytes = mold::kDefaultBufferBytes) : receiver(kSession, 1, buffer_bytes, 8) {}

    void take(const Buffer& datagram) {
        receiver.receive(datagram, [&](mold::Bytes m) { got.push_back(m[0]); });
    }

    bool asks(std::uint64_t now, std::uint64_t first, std::uint16_t count) {
        const auto request = receiver.poll(now);
        return request && *request == mold::Header{kSession, first, count};
    }
};

Buffer numbers(std::uint8_t last) {
    Buffer out;
    for (std::uint8_t i = 1; i <= last; ++i) out.push_back(i);
    return out;
}

void test_in_order() {
    Client c;
    c.take(data(1, 2));
    c.take(data(3, 3));
    CHECK(c.got == numbers(5));
    CHECK(c.receiver.expected() == 6);
    CHECK(!c.receiver.poll(0).has_value());
    CHECK(c.receiver.counts().gaps == 0);
}

void test_gap_and_fill() {
    Client c;
    c.take(data(1, 2));
    c.take(data(5, 2));
    c.take(data(7, 1));
    CHECK(c.got == numbers(2));
    CHECK(c.receiver.counts().gaps == 1 && c.receiver.counts().held == 2);
    CHECK(c.asks(0, 3, 2));
    c.take(data(3, 2));
    CHECK(c.got == numbers(7));
    CHECK(c.receiver.held_bytes() == 0);
    CHECK(!c.receiver.poll(1).has_value());
}

void test_duplicates_and_overlap() {
    Client c;
    c.take(data(1, 3));
    c.take(data(1, 3));
    c.take(data(2, 2));
    CHECK(c.got == numbers(3) && c.receiver.counts().duplicates == 2);
    c.take(data(2, 4));
    CHECK(c.got == numbers(5) && c.receiver.counts().overlaps == 1);

    // Held packets that overlap each other, and two that start at one number.
    c.take(data(8, 2));
    c.take(data(8, 1));
    c.take(data(8, 3));
    c.take(data(6, 2));
    CHECK(c.got == numbers(10));  // only the longest packet at 8 holds message 10
    c.take(data(13, 2));
    c.take(data(12, 2));
    c.take(data(11, 1));
    CHECK(c.got == numbers(14));
    CHECK(c.receiver.held_bytes() == 0);
}

void test_heartbeat() {
    Client c;
    c.take(data(1, 2));
    c.take(mold::heartbeat(kSession, 3));
    c.take(mold::heartbeat(kSession, 2));
    CHECK(!c.receiver.poll(0).has_value());
    // Messages 3 and 4 were lost and no later data says so.
    c.take(mold::heartbeat(kSession, 5));
    CHECK(c.asks(1, 3, 2));
    c.take(data(3, 2));
    CHECK(c.got == numbers(4) && !c.receiver.complete());
}

void test_end_of_session() {
    Client c;
    c.take(data(1, 2));
    c.take(mold::end_of_session(kSession, 5));
    CHECK(!c.receiver.complete());
    CHECK(c.asks(0, 3, 2));
    c.take(data(3, 2));
    CHECK(c.receiver.complete());

    Client same;
    same.take(data(1, 2));
    same.take(mold::end_of_session(kSession, 3));
    CHECK(same.receiver.complete() && !same.receiver.poll(0).has_value());

    Client below;
    below.take(data(1, 4));
    below.take(mold::end_of_session(kSession, 3));
    CHECK(!below.receiver.complete());
    below.take(mold::end_of_session(kSession, 5));
    CHECK(below.receiver.complete() && below.got == numbers(4));
}

void test_requests() {
    Client c;
    c.take(data(10, 1));
    CHECK(c.asks(0, 1, 9));
    // Nothing came of it. It is asked again after the time limit and not before.
    CHECK(!c.receiver.poll(7).has_value());
    CHECK(c.asks(8, 1, 9));
    CHECK(c.receiver.counts().repeats == 1);
    // A reply that holds fewer messages than asked for leads to a request for the rest.
    c.take(data(1, 4));
    CHECK(c.asks(9, 5, 5));
    c.take(data(5, 5));
    CHECK(c.got == numbers(10));
    CHECK(c.receiver.counts().requests == 3);
}

void test_buffer_limit() {
    // A one message packet is 23 bytes, so two fit in 50 and a third does not.
    CHECK(data(3, 1).size() == 23);
    Client c(50);
    c.take(data(3, 1));
    c.take(data(4, 1));
    c.take(data(5, 1));
    CHECK(c.receiver.held_bytes() == 46);
    CHECK(c.receiver.counts().discarded == 1 && c.receiver.counts().max_held_bytes == 46);
    CHECK(c.asks(0, 1, 2));
    c.take(data(1, 2));
    CHECK(c.got == numbers(4));
    // The discarded message is asked for again.
    CHECK(c.asks(1, 5, 1));
    c.take(data(5, 1));
    CHECK(c.got == numbers(5) && !c.receiver.missing());
}

void test_refused_and_other_session() {
    Client c;
    Buffer cut = data(1, 2);
    cut.pop_back();
    c.take(cut);
    CHECK(c.got.empty() && c.receiver.counts().refused == 1);
    c.take(data(1, 1));
    CHECK(c.got == numbers(1));

    Buffer other = data(2, 1);
    other[0] = 'X';
    c.take(other);
    CHECK(c.receiver.wrong_session());
    c.take(data(2, 1));
    c.take(mold::end_of_session(kSession, 2));
    CHECK(c.got == numbers(1) && !c.receiver.complete() && !c.receiver.poll(0).has_value());
}

void test_request_delay() {
    mold::Receiver receiver(kSession, 1, mold::kDefaultBufferBytes, 8, 3);
    Buffer got;
    const auto take = [&](const Buffer& d) { receiver.receive(d, [&](mold::Bytes m) { got.push_back(m[0]); }); };
    const auto asks = [&](std::uint64_t now, std::uint64_t first, std::uint16_t count) {
        const auto request = receiver.poll(now);
        return request && *request == mold::Header{kSession, first, count};
    };
    // The other line brings message 1 inside the delay, so nothing is asked for.
    take(data(2, 1));
    CHECK(!receiver.poll(10).has_value());
    CHECK(!receiver.poll(12).has_value());
    take(data(1, 1));
    CHECK(got == numbers(2) && !receiver.poll(13).has_value());
    CHECK(receiver.counts().requests == 0);
    // Neither line brings message 3. The delay counts from the poll that first saw it.
    take(data(4, 1));
    CHECK(!receiver.poll(20).has_value());
    CHECK(!receiver.poll(22).has_value());
    CHECK(asks(23, 3, 1));
    // Asked for again after the retry limit, with no second delay added.
    CHECK(!receiver.poll(30).has_value());
    CHECK(asks(31, 3, 1));
    CHECK(receiver.counts().requests == 2 && receiver.counts().repeats == 1);

    // Two holes. When the first is filled, the second waits the whole delay again.
    take(data(3, 1));
    take(data(6, 1));
    take(data(8, 1));
    CHECK(!receiver.poll(40).has_value());
    CHECK(!receiver.poll(42).has_value());
    take(data(5, 1));
    CHECK(!receiver.poll(43).has_value());
    CHECK(!receiver.poll(45).has_value());
    CHECK(asks(46, 7, 1));
}

// The framed stream of the one byte messages 1 to 9.
void test_rewind_server() {
    Buffer framed;
    for (std::uint8_t i = 1; i <= 9; ++i) framed.insert(framed.end(), {0, 1, i});
    // Room for a header and three messages.
    const auto server = mold::RewindServer::make(framed, kSession, 1, 29);
    CHECK(server.has_value());
    if (!server) return;
    auto ask = [&](std::uint64_t first, std::uint16_t count) {
        return server->reply(mold::encode_request({kSession, first, count}));
    };
    CHECK(ask(2, 2) == data(2, 2));
    CHECK(ask(2, 8) == data(2, 3));  // only those that fit whole
    CHECK(ask(8, 8) == data(8, 2));  // only those it holds
    CHECK(!ask(10, 1).has_value());
    CHECK(!ask(0, 1).has_value());
    CHECK(!ask(1, 0).has_value());
    CHECK(!server->reply(Buffer(19, 0)).has_value());
    CHECK(!server->reply(mold::encode_request({mold::Session{}, 1, 1})).has_value());
    CHECK(!mold::RewindServer::make(mold::Bytes(framed).first(framed.size() - 1), kSession, 1).has_value());
    // Nine messages need the number after the ninth to fit in 64 bits.
    const std::uint64_t last = std::numeric_limits<std::uint64_t>::max();
    CHECK(mold::RewindServer::make(framed, kSession, last - 9).has_value());
    CHECK(!mold::RewindServer::make(framed, kSession, last - 8).has_value());
}

mold::PacketReplayOptions options_for(std::uint64_t seed) {
    mold::PacketReplayOptions o;
    o.seed = seed;
    o.max_packet = 100 + 50 * (seed % 4);
    // Replies cut to another size than the data lead to packets that overlap.
    o.rewind_max_packet = 60 + 40 * (seed % 5);
    // Every third seed has a buffer of a few packets, so that it fills.
    if (seed % 3 == 0) o.buffer_bytes = 600;
    o.faults.drop = static_cast<std::uint32_t>(seed * 37 % 301);
    o.faults.duplicate = static_cast<std::uint32_t>(seed * 53 % 201);
    o.faults.delay = static_cast<std::uint32_t>(seed * 71 % 401);
    o.faults.max_delay = 1 + static_cast<std::uint32_t>(seed % 20);
    return o;
}

struct Totals {
    std::uint64_t dropped = 0, duplicated = 0, delayed = 0, requests_dropped = 0, retransmitted = 0;
    std::uint64_t duplicates = 0, overlaps = 0, held = 0, discarded = 0, gaps = 0, repeats = 0;
};

// Stops at the first seed that does not end as the clean replay does.
template <typename Link>
void replay_seeds(mold::Bytes stream, const ReplayResult& clean, std::uint64_t first, std::uint64_t last,
                  Link& link, Totals& t) {
    for (std::uint64_t seed = first; seed <= last; ++seed) {
        const auto options = options_for(seed);
        const auto r = mold::replay_through_packets(stream, synthetic::kLocate, options, link);
        CHECK(r.has_value());
        if (!r) return;
        if (!r->complete || r->book != clean) {
            std::fprintf(stderr, "seed %llu: %s and the book differs from the clean replay: %s\n",
                         static_cast<unsigned long long>(seed), r->complete ? "complete" : "not complete",
                         r->book == clean ? "no" : "yes");
            ++failures;
            return;
        }
        CHECK(r->receiver.max_held_bytes <= options.buffer_bytes);
        t.dropped += r->downstream.dropped;
        t.duplicated += r->downstream.duplicated;
        t.delayed += r->downstream.delayed;
        t.requests_dropped += r->requests.dropped;
        t.retransmitted += r->retransmitted;
        t.duplicates += r->receiver.duplicates;
        t.overlaps += r->receiver.overlaps;
        t.held += r->receiver.held;
        t.discarded += r->receiver.discarded;
        t.gaps += r->receiver.gaps;
        t.repeats += r->receiver.repeats;
    }
}

void test_seeded_replays() {
    const Buffer stream = synthetic::Feed(11).make(500);
    const ReplayResult clean = replay_one_thread(stream, synthetic::kLocate);
    CHECK(clean.messages == 500 && clean.mismatches == 0 && clean.parse_errors == 0);

    mold::MemoryLink memory;
    Totals t;
    replay_seeds(stream, clean, 1, 1000, memory, t);
    if (failures != 0) return;
    // Every kind of fault and every way of recovering happened somewhere.
    CHECK(t.dropped > 0 && t.duplicated > 0 && t.delayed > 0 && t.requests_dropped > 0);
    CHECK(t.retransmitted > 0 && t.duplicates > 0 && t.overlaps > 0 && t.held > 0);
    CHECK(t.discarded > 0 && t.gaps > 0 && t.repeats > 0);
    std::printf("1000 seeds: %llu packets dropped, %llu gaps, %llu replies, %llu discarded\n",
                static_cast<unsigned long long>(t.dropped), static_cast<unsigned long long>(t.gaps),
                static_cast<unsigned long long>(t.retransmitted), static_cast<unsigned long long>(t.discarded));
}

void test_two_lines() {
    const Buffer stream = synthetic::Feed(11).make(500);
    const ReplayResult clean = replay_one_thread(stream, synthetic::kLocate);
    mold::MemoryLink memory;

    // One line loses everything and the other nothing, so nothing is asked for.
    for (const bool first_dead : {true, false}) {
        mold::PacketReplayOptions o;
        o.max_packet = 100;
        o.second_line = true;
        (first_dead ? o.faults : o.second_faults).drop = 1000;
        const auto r = mold::replay_through_packets(stream, synthetic::kLocate, o, memory);
        CHECK(r && r->complete && r->book == clean);
        CHECK(r && r->receiver.requests == 0 && r->retransmitted == 0);
    }

    // Nothing is lost and packets only run late, on both lines. A delay longer than
    // the latest packet asks for nothing, and no delay asks for what is on its way.
    for (const std::uint64_t request_delay : {std::uint64_t{9}, std::uint64_t{0}}) {
        mold::PacketReplayOptions o;
        o.max_packet = 100;
        o.second_line = true;
        o.faults.delay = o.second_faults.delay = 400;
        o.request_delay = request_delay;
        const auto r = mold::replay_through_packets(stream, synthetic::kLocate, o, memory);
        CHECK(r && r->complete && r->book == clean);
        CHECK(r && (r->receiver.requests == 0) == (request_delay != 0));
    }

    // The same losses with one line and with two. The second line draws its own.
    std::uint64_t one = 0, two = 0, undelayed = 0, second_dropped = 0;
    for (std::uint64_t seed = 1; seed <= 1000; ++seed) {
        mold::PacketReplayOptions o = options_for(seed);
        o.request_delay = o.faults.max_delay + 1;
        const auto single = mold::replay_through_packets(stream, synthetic::kLocate, o, memory);
        o.second_line = true;
        o.second_faults = o.faults;
        const auto both = mold::replay_through_packets(stream, synthetic::kLocate, o, memory);
        o.request_delay = 0;
        const auto at_once = mold::replay_through_packets(stream, synthetic::kLocate, o, memory);
        CHECK(at_once && at_once->complete && at_once->book == clean);
        if (!at_once) return;
        const bool equal = single && both && single->complete && both->complete && single->book == clean &&
                           both->book == clean && both->receiver.max_held_bytes <= o.buffer_bytes;
        CHECK(equal);
        if (!equal) {
            std::fprintf(stderr, "two lines: seed %llu\n", static_cast<unsigned long long>(seed));
            return;
        }
        one += single->receiver.requests;
        two += both->receiver.requests;
        undelayed += at_once->receiver.requests;
        second_dropped += both->second.dropped;
    }
    CHECK(second_dropped > 0 && two > 0 && two < one);
    std::printf("1000 seeds: %llu requests with one line, %llu with two, %llu with two and no delay\n",
                static_cast<unsigned long long>(one), static_cast<unsigned long long>(two),
                static_cast<unsigned long long>(undelayed));
}

// The run that results/packet-recovery.md records, on a synthetic stream long enough
// that packets are lost and asked for again. A locate that names no stock must fail,
// since it would compare nothing.
void test_day_runs() {
    const Buffer stream = synthetic::Feed(11).make(5000);
    std::uint64_t requests = 0;
    CHECK(day::replay_with_two_lines(stream, synthetic::kLocate, 0, &requests));
    CHECK(requests > 0);
    CHECK(!day::replay_with_two_lines(stream, synthetic::kLocate + 2));
    CHECK(day::replay_with_two_lines(stream, synthetic::kLocate, 5));
    CHECK(!day::replay_with_two_lines(stream, synthetic::kLocate, 6));
}

int run_day(int argc, char** argv) {
    const char* const usage = "usage: packet_replay_test day <slice file> <stock locate> [seed]\n";
    if (argc != 4 && argc != 5) {
        std::fputs(usage, stderr);
        return 2;
    }
    const char* const path = argv[2];
    const char* const locate_text = argv[3];
    const char* const seed_text = argc == 5 ? argv[4] : "0";
    char* seed_end = nullptr;
    const unsigned long long seed = std::strtoull(seed_text, &seed_end, 10);
    char* end = nullptr;
    const unsigned long locate = std::strtoul(locate_text, &end, 10);
    std::ifstream in(path, std::ios::binary);
    if (!in || end == locate_text || *end != '\0' || locate > 65535 || seed_end == seed_text ||
        *seed_end != '\0') {
        std::fputs(usage, stderr);
        return 2;
    }
    const Buffer bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return day::replay_with_two_lines(bytes, static_cast<std::uint16_t>(locate), seed) ? EXIT_SUCCESS : EXIT_FAILURE;
}

void test_loopback() {
    const Buffer stream = synthetic::Feed(11).make(500);
    const ReplayResult clean = replay_one_thread(stream, synthetic::kLocate);
    Totals t;
    // New sockets for each seed, so that no datagram of one run reaches the next.
    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        mold::UdpLink link;
        CHECK(link.ok());
        if (!link.ok()) return;
        replay_seeds(stream, clean, seed, seed, link, t);
    }
    CHECK(t.dropped > 0 && t.retransmitted > 0);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "day") == 0) return run_day(argc, argv);
    const bool only_seeds = argc > 1 && std::strcmp(argv[1], "seeds") == 0;
    if (!only_seeds) {
        test_in_order();
        test_gap_and_fill();
        test_duplicates_and_overlap();
        test_heartbeat();
        test_end_of_session();
        test_requests();
        test_buffer_limit();
        test_refused_and_other_session();
        test_request_delay();
        test_rewind_server();
        test_two_lines();
        test_day_runs();
        test_loopback();
    }
    if (failures == 0) test_seeded_replays();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    std::puts("packet replay: all checks passed");
    return EXIT_SUCCESS;
}
