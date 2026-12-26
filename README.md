# Replay order book

Replay order book is a study of data structures and measurement in C++20. It builds a limit order book, the record of an instrument's resting buy and sell orders by price, from a replayed public market data feed. It is not a trading system. The parser, the books, the lock free queue that connects them and the harness that times them are written and tested. So is a packet path that recovers lost packets. No timing run on the recorded day has been made yet, so the project reports no latency figure.

## Status

The work follows six steps in order. The first four are done, and the fifth has begun.

| Step | State |
| --- | --- |
| 1. Data terms | Done |
| 2. Feed parser | Done |
| 3. Two books compared | Done |
| 4. Lock free queue | Done |
| 5. Timing harness | Written, no run recorded |
| 6. Write up of measured results | Not started |

### 1. Data terms

No terms that allow republishing the Nasdaq sample files were found, so this repository stores no Nasdaq data. `scripts/fetch_itch.py` downloads a named file from the public Nasdaq sample directory, computes its md5 and cuts out the messages of one stock into a slice file.

### 2. Feed parser

The parser reads the order messages of Nasdaq TotalView-ITCH 5.0: add (`A`, `F`), execute (`E`, `C`), cancel (`X`), delete (`D`) and replace (`U`). Field offsets follow sections 1.3 and 1.4 of the Nasdaq specification. It reads a two byte big endian length before each message, the framing described in section 1.1 of the Nasdaq BinaryFILE specification, version 1.00, where a zero length message marks the end of a session. Every frame of the 01302020 sample day followed it, and the file ended on a frame boundary. Prices stay as integers with four implied decimal places.

### 3. Two books compared

There are two books for one instrument each. The reference book keeps its price levels and its live orders in `std::map`. It is slow on purpose and easy to read. The fast book keeps each side as one sorted array with the best price at the back, and its live orders in a flat hash table with linear probing and backward shift deletion. Both take the parser's messages and say whether the message changed the book, did not concern it, or could not be applied, such as an order with more shares taken than it has left.

`tests/book_test.cpp` states a small book by hand and checks both books against it. It then feeds both books four synthetic streams of up to 300,000 messages, with invalid messages mixed in, and compares their results and their whole state after every message. The streams come from fixed seeds and use no Nasdaq data.

`tools/replay_compare.cpp` replays a slice through both books and compares them after every message. On December 16, 2026 the two books agreed on all 2,008,973 AAPL messages of the 01302020 file. [`results/book-comparison.md`](results/book-comparison.md) has the file, its md5 and the counts.

### 4. Lock free queue

`include/rob/spsc_queue.hpp` is a bounded queue for one producer thread and one consumer thread. It is a ring with a power of two capacity and two atomic indices, each on its own 64 byte cache line. Each side keeps a copy of the other side's index and reads the real one only when the copy says the ring is full or empty. [`docs/memory-ordering.md`](docs/memory-ordering.md) lists every atomic operation with its memory order and the reason for it.

`tests/spsc_queue_test.cpp` covers a full and an empty ring, the wrap from the last slot to the first, and an element type that counts its constructions and destructions. `tests/spsc_stress.cpp` sends 10 million numbered elements between two threads and checks their order and a checksum of both ends. ThreadSanitizer checks the same run in CI. Four further builds each relax one of the queue's acquire and release operations, and their tests pass only when ThreadSanitizer reports a data race.

`tools/replay_compare.cpp` replays a slice a second time with the parser on a thread of its own and the queue in between. Both replays fold the result and the state of the fast book after every message into a hash, and the tool fails when the two hashes differ. On December 23, 2026 both replays of the AAPL messages gave the same hash, with no mismatch between the books.

### 5. Timing harness

`tools/latency.cpp` runs the parser on one pinned thread and the fast book on another, with the queue in between, and stamps every message three times: when it was due, when the book thread took it from the queue, and when the book was updated. Service time is the last minus the second. Response time is the last minus the first, so a message that waits behind a slow one shows its whole wait. The load is a stated rate, the recorded timestamps at a stated speed up, or as fast as the queue takes it. [`docs/timing-method.md`](docs/timing-method.md) describes the clock, the record of each run and what the stamps leave out.

`scripts/run_latency.py` starts the harness and records the machine. `scripts/check_results.py` computes p50, p99 and p99.9 with their intervals from the raw stamps, and its check mode computes them again and fails when a stored figure differs. `scripts/predict_response.py` predicts the response time from the service times and the schedule with Lindley's recursion, so the measurement can be held against a model. `scripts/pack_samples.py` packs the stamps for a release without those of the paced runs, which repeat the spacing of the Nasdaq timestamps. The step still needs its runs on the recorded day.

<!-- results table begin -->
No run is recorded yet.
<!-- results table end -->

### 6. Write up

Not started. It will report, with a figure, what was measured, on which machine, and what the results do not show.

## Packet path

A market data feed arrives in network packets, and a packet can be lost, repeated or overtaken by a later one. Nasdaq's MoldUDP64 protocol numbers every message, so a receiver can notice a gap and ask for the missing messages again. This part of the project puts that protocol in front of the parser.

`include/rob/moldudp64.hpp` builds and reads the packets. The receiver in `include/rob/mold_receiver.hpp` hands each message on once and in order, holds packets that arrive ahead of a gap, up to 1 MiB by default, and requests what is missing from a rewind server. [`docs/packet-path.md`](docs/packet-path.md) lists each way the sequence can break, what the receiver does and the test that covers it.

`tests/packet_replay_test.cpp` sends a synthetic stream of 500 messages through the packet path under 1,000 seeds of lost, repeated and delayed packets, and requires each run to end with the book hash of the single thread replay. It also runs 20 seeds through UDP sockets on 127.0.0.1. Two further builds each break one line of the receiver, and their tests pass only when a seeded replay ends with a different book.

On December 24, 2026 the AAPL messages went through the packet path inside one process in five runs, with loss rates from 0.1 to 10 percent and, in one run, repeated and delayed packets as well. Each ended with the book hash of the single thread replay and no mismatch between the two books. [`results/packet-recovery.md`](results/packet-recovery.md) has the rates, seeds and counts.

The receiver can also read a second line that carries the same packets, taking whichever copy of a message comes first. It can also wait a set time before it asks for a missing message, which saves a request when the other copy is only late. On December 26, 2026 the AAPL messages went over two simulated lines at the same five sets of rates, with and without that wait, and all ten runs ended with the same book hash and no mismatch. In the runs that lost 10 percent of the packets the receiver sent 5,269 requests with one line and 453 with two and no wait. Nothing was sent beyond one machine, and no time the packet path takes is measured.

## Build and test

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --build-config Release --output-on-failure
```

The code is C++20. A Visual Studio generator, the usual default on Windows, takes the build type from `--config` and `--build-config`, and `ctest` runs no test there without `--build-config`. Makefile generators and the single configuration Ninja generator take it from `CMAKE_BUILD_TYPE`. CI runs these commands on Linux and Windows, and runs them again with Debug in place of Release.

Two more CI jobs run the whole suite on Linux with Clang, one under ThreadSanitizer and one under AddressSanitizer with UndefinedBehaviorSanitizer. Each needs a build directory of its own, configured with one of these commands. The build and test steps are then `cmake --build` and `ctest --test-dir` on that directory:

```
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++ -DROB_SANITIZER=thread
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++ -DROB_SANITIZER=address
```

## License

The code is released under the MIT License, in [`LICENSE`](LICENSE).
