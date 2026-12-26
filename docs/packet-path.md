# The packet path

A market data feed arrives as network packets, and a packet can be lost, repeated or overtaken by a later one. Nasdaq's MoldUDP64 protocol numbers every message so that a receiver can notice this and ask for the messages again. This document describes the packets, what `include/rob/moldudp64.hpp` builds and reads, and how the receiver in `include/rob/mold_receiver.hpp` handles each way a sequence can break.

The source is the [MoldUDP64 Protocol Specification](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/moldudp64.pdf), version 1.00, whose last revision is dated August 2, 2024. It was read on December 24, 2026. Where the specification states no rule, the text below says that the rule is a choice made here.

The packets, the receiver and the rewind server are written and tested on synthetic messages. [`results/packet-recovery.md`](../results/packet-recovery.md) records the recorded day run through them with packets lost. No time the packet path takes is measured.

## Downstream packet

A downstream packet is a 20 byte header followed by message blocks. All numbers are unsigned and big endian.

| Field | Offset | Length | Meaning |
| --- | --- | --- | --- |
| Session | 0 | 10 | Alphanumeric name of the session the packet belongs to |
| Sequence Number | 10 | 8 | Sequence number of the first message in the packet |
| Message Count | 18 | 2 | Number of message blocks in the packet |

The messages after the first are numbered one by one from the header's Sequence Number. The specification does not say how a short session name is padded, so the code carries the 10 bytes as they are.

A message block is a two byte Message Length followed by that many bytes of data. The length does not count its own two bytes, and it may be zero. The first block starts at offset 20 and each later block follows the one before it. An ITCH file in the BinaryFILE framing puts the same two byte length before every message, so a message keeps its bytes when it moves from the file into a packet. A frame of length zero is carried as a message of length zero.

The sender chooses the largest packet. The default here is 1472 bytes, which is the UDP payload that fits the 1500 byte Ethernet MTU over IPv4 without options.

## Heartbeat and end of session

A Message Count of zero marks a heartbeat. The specification says a server typically sends one each second, with the next expected Sequence Number, so that a receiver can detect loss while no messages flow.

A Message Count of `0xFFFF` marks the end of the session. These packets are sent for a short while in place of heartbeats and carry the next expected Sequence Number. Re requests can still be made while they continue. One data packet can therefore hold at most 65534 messages.

## Request packet

A receiver asks a re request server for missing messages with a 20 byte packet.

| Field | Offset | Length | Meaning |
| --- | --- | --- | --- |
| Session | 0 | 10 | Session being asked about |
| Sequence Number | 10 | 8 | First message wanted |
| Requested Message Count | 18 | 2 | Number of messages wanted |

The reply is an ordinary downstream packet sent back to the asker. If the messages asked for do not fit in one packet, the reply holds only those that fit whole, and the receiver has to ask again for the rest.

## Packets the reader refuses

The specification gives no rule for a damaged packet. As a choice made here, the reader accepts a packet only when its bytes are exactly what its header announces. It refuses the packet in these cases:

| Case | Status | Test in `tests/moldudp64_test.cpp` |
| --- | --- | --- |
| Fewer than 20 bytes | `TooShort` | `test_refused` |
| A message block runs past the end of the packet | `TruncatedBlock` | `test_refused` |
| Bytes remain after the last block, or follow a heartbeat or end of session header | `TrailingBytes` | `test_refused` |
| The number that follows the last message does not fit in 64 bits | `SequenceOverflow` | `test_refused` |

A request is read only when it is exactly 20 bytes.

## Gap cases

The receiver keeps the sequence number it expects next. It starts from a session name and a sequence number given to it. The receiver example in the specification takes the session from the first packet instead, and gives a configured session and number only to a restarted client. Starting from given values is a choice made here. The reader and the builder assume no first number.

Each test below is a function in `tests/packet_replay_test.cpp`.

| Arrival | Handling | Test |
| --- | --- | --- |
| The packet starts at the expected number | Apply its messages, then any held packets that now follow | `test_in_order`, `test_gap_and_fill` |
| The packet starts after the expected number | Hold it in the recovery buffer and request the missing range | `test_gap_and_fill` |
| Every message in the packet was already applied | Drop it as a duplicate | `test_duplicates_and_overlap` |
| The packet starts before the expected number and ends after it | Skip the applied messages and apply the rest | `test_duplicates_and_overlap` |
| Two held packets start at one number | Keep the one with more messages | `test_duplicates_and_overlap` |
| A heartbeat names a number above the expected one | Messages were lost with no later data to show it, so request them | `test_heartbeat` |
| A heartbeat names a number at or below the expected one | No action | `test_heartbeat` |
| End of session names a number above the expected one | Request the missing messages while these packets continue | `test_end_of_session` |
| End of session names the expected number | The session is complete if no named message is missing | `test_end_of_session` |
| End of session names a number below the expected one | No action, since the packet is stale | `test_end_of_session` |
| A reply holds fewer messages than were asked for | Request the rest | `test_requests` |
| A request or its reply is lost | Ask again after a time limit | `test_requests` |
| The other line brings a missing message before its request is due | Apply it and ask for nothing | `test_request_delay` |
| The buffer is full | Discard the packet and request its messages later | `test_buffer_limit` |
| The packet names another session | Stop and report it | `test_refused_and_other_session` |
| The reader refuses the packet | Count it and treat it as lost | `test_refused_and_other_session` |

The receiver example in the specification sends a request when a number does not match and then waits for a new packet. Holding the later packets is a choice made here, so that one lost packet does not mean requesting again everything that arrived after it.

## Recovery buffer

The receiver holds the packets that arrived ahead of a gap, up to 1 MiB of packet bytes by default. A packet that would pass the limit is discarded. A packet that starts at or before the expected number is applied without being held, so a full buffer cannot stop progress. One request is open at a time. It covers the messages from the expected number up to the first held packet, or up to the last number any packet has named, and at most 65534 of them. If the expected number has not moved after a time limit, the request is sent again.

## Two lines

One receiver can read two lines that carry the same packets. It takes whichever copy of a message comes first and drops the other as a duplicate, so it needs no separate arbiter. Reading two lines this way is a choice made here. A request sent the moment one line shows a gap can be wasted, because the other line may be about to fill it. The receiver therefore takes a request delay: it first asks for a number only once it has been missing for that long. The delay is zero by default, and it starts again each time the expected number moves and leaves another number missing, so recovering a long run that needs several replies waits once for each.

In `include/rob/packet_replay.hpp` the second line draws its own faults from the same seed. The replies to requests use the first line. The delay saves a request only when a copy is late and not lost. When both lines lose a message, waiting puts the request off and packets keep arriving behind the gap.

`test_two_lines` checks that nothing is requested while one line loses everything and the other nothing. With packets late on both lines and none lost, it checks that a delay longer than the latest packet asks for nothing and that no delay does ask. It then runs 1,000 seeds with one line and with two, requires every run to end with the clean book hash, and requires fewer requests in total with two. In a run of the test on December 25, 2026, those seeds, with losses of up to 30 percent and a 600 byte buffer on every third one, made 140,008 requests with one line, 86,339 with two and the delay, and 80,806 with two and no delay, so under that much loss the delay cost requests. Both lines are simulated in one process. [`results/packet-recovery.md`](../results/packet-recovery.md) has the runs of the recorded day with one line and with two. There the delay saved requests in the run with late packets. In the runs that only lost packets it saved none, and at 5 and 10 percent loss it cost some.

## Rewind server

`RewindServer` holds every message of the session and answers a request with one packet of as many of the messages asked for as fit whole. Its largest packet is set apart from the sender's, so a reply can end in the middle of a packet that was lost or delayed. The specification states no rule for a request it cannot serve. As a choice made here, a malformed request, another session, a count of zero and a number the server does not hold get no reply.

## Faults and links

`include/rob/packet_replay.hpp` sends a framed stream through the packet path. Each packet in either direction can be dropped, sent twice or delayed, so that later ones overtake it. The draws come from a stated seed, and time is counted in ticks, so a run through `MemoryLink` in one process repeats exactly. `UdpLink` in `include/rob/udp_loopback.hpp` carries the same packets between two UDP sockets bound to 127.0.0.1. Unicast on loopback stands in for the multicast of a real feed. Nothing is sent beyond the machine, and arrival times on a socket are not fixed by the seed.

`test_seeded_replays` runs a synthetic stream of 500 messages under 1,000 seeds, with losses of up to 30 percent, and requires each run to end with the same counts and book hash as the single thread replay. Every third seed limits the buffer to 600 bytes. `test_loopback` runs 20 seeds through the sockets. Two further builds each break one line of the receiver, and their tests pass only when a seeded replay ends with a different book.
