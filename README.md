# replay-order-book

A limit order book in C++20, fed by a replayed public market data feed, with its latency measured at p50, p99 and p99.9.

## Status

The repository holds the parser for the order messages of Nasdaq TotalView-ITCH 5.0 and its tests. It reads add (`A`, `F`), execute (`E`, `C`), cancel (`X`), delete (`D`) and replace (`U`) messages, and it reads a two byte length prefix before each message. The sample files are laid out that way as far as I know, but the specification does not describe the prefix and I have not checked it against a downloaded file. Prices stay as integers with four implied decimal places. Field offsets follow section 1.3 and 1.4 of the Nasdaq specification.

There are two books for one instrument each. The reference book keeps its price levels and its live orders in `std::map`. It is slow on purpose and easy to read. The fast book keeps each side as one sorted array with the best price at the back, and its live orders in a flat hash table with linear probing and backward shift deletion. Both take the parser's messages and say whether the message changed the book, did not concern it, or could not be applied, such as an order with more shares taken than it has left.

`tests/book_test.cpp` states a small book by hand and checks both books against it. It then feeds both books four synthetic streams of up to 300,000 messages, with invalid messages mixed in, and compares their results and their whole state after every message. The streams come from a fixed seed and use no Nasdaq data. Replaying a full day through both books is not done yet.

The queue and the timing harness are not written yet. The tests build their messages from the specification and use no Nasdaq data.

## Build and test

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The code is C++20. CI runs the same three commands on Linux and Windows.
