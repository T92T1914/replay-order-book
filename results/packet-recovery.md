# Packet recovery on the recorded day

The AAPL messages of the 01302020 Nasdaq sample file, sent through MoldUDP64 packets with packets lost, ended in the same books as the replay that reads the file directly. Five runs with stated fault rates were made on December 24, 2026. Each ended with no mismatch between the reference book and the fast book and with the book hash of the single thread replay, `733d0fba82725911`. Ten more runs on December 26, 2026 sent the same messages over two simulated feed lines at the same rates and ended the same way.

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

## Two feed lines

The test program `tests/packet_replay_test.cpp` has a `day` mode that repeats the five runs and adds two runs with a second line at each rate. The second line carried the same data, heartbeat and end of session packets as the first. It lost, repeated and delayed them at the same rates, with draws of its own from the same seed. Both lines and their losses are simulated inside one process. The receiver took whichever copy of a message came first, and the replies to its requests came over the first line.

In one of the two runs the receiver asked for a missing message at once. In the other it first asked for a message once it had been missing for 9 ticks, one more than the longest delay of a packet, so that a late copy on either line could still arrive.

| Lost | Sent twice | Delayed | Seed | Lines | Request delay, ticks | Packets lost, first line | Packets lost, second line | Requests lost | Gaps | Requests sent | Retransmits | Largest recovery buffer, bytes |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0.1% | 0% | 0% | 1 | 1 | 0 | 39 | 0 | 0 | 36 | 36 | 36 | 1,471 |
| 0.1% | 0% | 0% | 1 | 2 | 0 | 39 | 51 | 0 | 2 | 1 | 1 | 1,465 |
| 0.1% | 0% | 0% | 1 | 2 | 9 | 39 | 51 | 0 | 2 | 1 | 1 | 14,629 |
| 1% | 0% | 0% | 2 | 1 | 0 | 465 | 0 | 5 | 428 | 442 | 437 | 14,560 |
| 1% | 0% | 0% | 2 | 2 | 0 | 463 | 445 | 0 | 26 | 6 | 6 | 1,468 |
| 1% | 0% | 0% | 2 | 2 | 9 | 463 | 445 | 0 | 26 | 6 | 6 | 14,607 |
| 5% | 0% | 0% | 3 | 1 | 0 | 2,426 | 0 | 125 | 1,983 | 2,407 | 2,282 | 45,105 |
| 5% | 0% | 0% | 3 | 2 | 0 | 2,321 | 2,230 | 3 | 220 | 112 | 109 | 13,145 |
| 5% | 0% | 0% | 3 | 2 | 9 | 2,322 | 2,230 | 4 | 219 | 118 | 114 | 37,814 |
| 10% | 0% | 0% | 4 | 1 | 0 | 4,966 | 0 | 549 | 3,132 | 5,269 | 4,720 | 62,610 |
| 10% | 0% | 0% | 4 | 2 | 0 | 4,507 | 4,476 | 46 | 553 | 453 | 407 | 47,905 |
| 10% | 0% | 0% | 4 | 2 | 9 | 4,514 | 4,476 | 50 | 572 | 517 | 467 | 59,686 |
| 1% | 1% | 1% | 5 | 1 | 0 | 465 | 0 | 5 | 794 | 814 | 819 | 13,221 |
| 1% | 1% | 1% | 5 | 2 | 0 | 454 | 422 | 0 | 63 | 17 | 17 | 1,471 |
| 1% | 1% | 1% | 5 | 2 | 9 | 454 | 422 | 0 | 55 | 2 | 2 | 23,301 |

The one line runs gave the counts of the first table again. No run discarded a packet for lack of buffer space, and all 15 ended with no mismatch and the book hash `733d0fba82725911`.

With two lines and no wait the receiver sent between 1 and 453 requests, against 36 to 5,269 with one line. The wait saved requests only in the runs with delayed packets, 2 against 17. In the runs that only lost packets it saved none and sent 118 against 112 and 517 against 453 at the two highest rates. The largest recovery buffer was larger with the wait at every rate, because packets keep arriving behind the gap. A gap that closes within the same tick, or before the wait ends, is counted and needs no request, so the two line runs count more gaps than requests.

## Build

Commit 8eae79e, built with CMake in Release with `cl` on Windows. The build passed 16 of 16 tests with `ctest` before the runs. The runs of the second table used commit 20f66ac, built the same way, which passed 20 of 20.

## Limits

1. One stock on one day, one seed for each set of rates. The 1,000 seed test uses a synthetic stream.
2. The packets stayed inside one process. The day was not sent through sockets, and nothing here describes a real network.
3. Loss is drawn independently for each packet. Real loss can come in bursts, and one cause can hit both lines at once. These runs model neither.
4. No time was measured. The result says that recovery gave the same books, and nothing about how long it took.
