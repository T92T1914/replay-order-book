# The packet path

A market data feed arrives as network packets, and a packet can be lost, repeated or overtaken by a later one. Nasdaq's MoldUDP64 protocol numbers every message so that a receiver can notice this and ask for the messages again. This document describes the packets, what `include/rob/moldudp64.hpp` builds and reads, and how a receiver is to handle each way a sequence can break.

The source is the [MoldUDP64 Protocol Specification](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/moldudp64.pdf), version 1.00, whose last revision is dated August 2, 2024. It was read on December 24, 2026. Where the specification states no rule, the text below says that the rule is a choice made here.

The packet format is written and tested. The receiver that handles gaps is not written yet.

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

This section is the plan for the receiver, which is not written yet. The receiver keeps the sequence number it expects next. It starts from a session name and a sequence number given to it. The receiver example in the specification takes the session from the first packet instead, and gives a configured session and number only to a restarted client. Starting from given values is a choice made here. The reader and the builder assume no first number.

| Arrival | Planned handling |
| --- | --- |
| The packet starts at the expected number | Apply its messages and advance, then apply any held packets that now follow |
| The packet starts after the expected number | Hold it in a bounded buffer and request the missing range |
| Every message in the packet was already applied | Drop it as a duplicate |
| The packet starts before the expected number and ends after it | Skip the applied messages and apply the rest |
| A heartbeat names a number above the expected one | Messages were lost with no later data to show it, so request them |
| A heartbeat names a number at or below the expected one | No action |
| End of session names a number above the expected one | Request the missing messages while these packets continue |
| End of session names the expected number | The session is complete |
| End of session names a number below the expected one | No action |
| A reply holds fewer messages than were asked for | Request the rest |
| A request or its reply is lost | Ask again after a time limit |
| The buffer is full | Discard the packet and request its messages later |
| The packet names another session | Stop and report an error |
| The reader refuses the packet | Treat it as lost |

The receiver example in the specification sends a request when a number does not match and then waits for a new packet. Holding the later packets is a choice made here, so that one lost packet does not mean requesting again everything that arrived after it.
