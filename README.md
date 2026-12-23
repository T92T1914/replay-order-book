# Replay order book

Replay order book is a study of data structures and measurement in C++20. It builds a limit order book, the record of an instrument's resting buy and sell orders by price, from a replayed public market data feed. It is not a trading system. The parser, the books and the lock free queue that will connect them are written and tested. The replay does not run through the queue yet, and the timing harness that will measure latency is not written, so the project reports no latency figure.

## Status

The work follows six steps in order. The first four are done.

| Step | State |
| --- | --- |
| 1. Data terms | Done |
| 2. Feed parser | Done |
| 3. Two books compared | Done |
| 4. Lock free queue | Done |
| 5. Timing harness | Not written |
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

### 5 and 6. Timing and results

Neither is written. Step 5 will put the queue between the parser and the book and measure the latency of each message at p50, p99 and p99.9. Step 6 will report, with a figure, what was measured, on which machine, and what the results do not show.

## Build and test

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The code is C++20. CI runs the same three commands on Linux and Windows, once in Debug and once in Release. Two more jobs run the whole suite on Linux with Clang, one under ThreadSanitizer and one under AddressSanitizer with UndefinedBehaviorSanitizer. Each needs a build directory of its own, configured with one of these commands and then built and tested as above:

```
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++ -DROB_SANITIZER=thread
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++ -DROB_SANITIZER=address
```

## License

The code is released under the MIT License, in [`LICENSE`](LICENSE).
