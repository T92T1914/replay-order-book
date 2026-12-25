# Packet recovery on the recorded day

The AAPL messages of the 01302020 Nasdaq sample file, sent through MoldUDP64 packets with packets lost, ended in the same books as the replay that reads the file directly. Five runs with stated fault rates were made on December 24, 2026. Each ended with no mismatch between the reference book and the fast book and with the book hash of the single thread replay, `733d0fba82725911`.

## What was read

The input is the slice described in [`book-comparison.md`](book-comparison.md): 2,008,973 messages of stock locate code 13, md5 `58810f05baaccc887254d4737bf15ee3`. The repository stores no Nasdaq data.

## Setup

`tools/packet_recovery.cpp` cut the messages into 42,569 data packets of at most 1,472 bytes and ran them through the packet path of [`docs/packet-path.md`](../docs/packet-path.md) inside one process. The rewind server cut its replies to the same size. The receiver numbered messages from 1, held at most 1 MiB behind a gap and repeated a request after 8 ticks without progress. A heartbeat followed every 16 data packets. A tick is one turn of the loop, in which at most one new data packet is sent, and not a unit of time.

Each rate is the chance that one packet is lost, sent twice or delayed, drawn for every packet in both directions from the stated seed. A delayed packet arrives 1 to 8 ticks late, so later packets can overtake it.

## Results

| Lost | Sent twice | Delayed | Seed | Packets lost toward the receiver | Requests lost | Gaps | Requests sent | Retransmits | Largest recovery buffer, bytes |
|---|---|---|---|---|---|---|---|---|---|
| 0.1% | 0% | 0% | 1 | 39 | 0 | 36 | 36 | 36 | 1,471 |
| 1% | 0% | 0% | 2 | 465 | 5 | 428 | 442 | 437 | 14,560 |
| 5% | 0% | 0% | 3 | 2,426 | 125 | 1,983 | 2,407 | 2,282 | 45,105 |
| 10% | 0% | 0% | 4 | 4,966 | 549 | 3,132 | 5,269 | 4,720 | 62,610 |
| 1% | 1% | 1% | 5 | 465 | 5 | 794 | 814 | 819 | 13,221 |

A gap is counted each time the receiver goes from having every message named so far to missing one. Packets lost toward the receiver include heartbeats, end of session packets and replies as well as data packets. The receiver discarded no packet for lack of buffer space in any run. Retransmits are the reply packets the rewind server sent. The second and fifth runs have different seeds, and their equal counts of lost packets and lost requests are a coincidence.

## Build

Commit 8eae79e, built with CMake in Release with `cl` on Windows. The build passed 16 of 16 tests with `ctest` before the runs.

## Limits

1. One stock on one day, one seed for each set of rates. The 1,000 seed test uses a synthetic stream.
2. The packets stayed inside one process. The day was not sent through sockets, and nothing here describes a real network.
3. Loss is drawn independently for each packet. Real loss can come in bursts, which these runs do not model.
4. No time was measured. The result says that recovery gave the same books, and nothing about how long it took.
