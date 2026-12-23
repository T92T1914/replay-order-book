# Replay order book

Replay order book is a study of data structures and measurement in C++20. It builds a limit order book, the record of an instrument's resting buy and sell orders by price, from a replayed public market data feed. It is not a trading system. The parser and the books are written and tested. The queue between them and the timing harness that will measure latency are not yet written, so the project reports no latency figure.

## Status

The work follows six steps in order. The first three are done.

| Step | State |
| --- | --- |
| 1. Data terms | Done |
| 2. Feed parser | Done |
| 3. Two books compared | Done |
| 4. Queue between parser and book | Not written |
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

### 4 to 6. Queue, timing and results

None of these is written. Step 4 will add a lock free queue with one producer and one consumer between the parser and the book. Step 5 will measure the latency of each message at p50, p99 and p99.9. Step 6 will report, with a figure, what was measured, on which machine, and what the results do not show.

## Build and test

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The code is C++20. CI runs the same three commands on Linux and Windows, once in Debug and once in Release.

## License

The code is released under the MIT License, in [`LICENSE`](LICENSE).
