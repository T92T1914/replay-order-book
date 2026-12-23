# replay-order-book

A limit order book in C++20, fed by a replayed public market data feed, with its latency measured at p50, p99 and p99.9.

## Status

The repository holds the parser for the order messages of Nasdaq TotalView-ITCH 5.0 and its tests. It reads add (`A`, `F`), execute (`E`, `C`), cancel (`X`), delete (`D`) and replace (`U`) messages, and it reads a two byte big endian length before each message. The Nasdaq BinaryFILE specification, version 1.00, section 1.1, describes that framing, and a zero length message marks the end of a session. Every frame of the 01302020 sample day followed it, and the file ended on a frame boundary. Prices stay as integers with four implied decimal places. Field offsets follow section 1.3 and 1.4 of the Nasdaq specification.

There are two books for one instrument each. The reference book keeps its price levels and its live orders in `std::map`. It is slow on purpose and easy to read. The fast book keeps each side as one sorted array with the best price at the back, and its live orders in a flat hash table with linear probing and backward shift deletion. Both take the parser's messages and say whether the message changed the book, did not concern it, or could not be applied, such as an order with more shares taken than it has left.

`tests/book_test.cpp` states a small book by hand and checks both books against it. It then feeds both books four synthetic streams of up to 300,000 messages, with invalid messages mixed in, and compares their results and their whole state after every message. The streams come from a fixed seed and use no Nasdaq data. `scripts/fetch_itch.py` downloads a named file from the public Nasdaq sample directory, computes its md5 and cuts out the messages of one stock into a slice file. `tools/replay_compare.cpp` replays such a slice through both books and compares them after every message. No Nasdaq data is stored in this repository, because I found no terms that allow republishing it. On December 16, 2026 the two books agreed on all 2,008,973 AAPL messages of the 01302020 file. `results/book-comparison.md` has the file, its md5 and the counts.

The queue and the timing harness are not written yet.

## Build and test

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The code is C++20. CI runs the same three commands on Linux and Windows, once in Debug and once in Release.

## License

The code is released under the MIT License, in [`LICENSE`](LICENSE).
