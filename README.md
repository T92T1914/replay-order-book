# replay-order-book

A limit order book in C++20, fed by a replayed public market data feed, with its latency measured at p50, p99 and p99.9.

## Status

The repository holds the parser for the order messages of Nasdaq TotalView-ITCH 5.0 and its tests. It reads add (`A`, `F`), execute (`E`, `C`), cancel (`X`), delete (`D`) and replace (`U`) messages, and it reads a two byte length prefix before each message. The sample files are laid out that way as far as I know, but the specification does not describe the prefix and I have not checked it against a downloaded file. Prices stay as integers with four implied decimal places. Field offsets follow section 1.3 and 1.4 of the Nasdaq specification.

The order book, the queue and the timing harness are not written yet. The tests build their messages from the specification and use no Nasdaq data.

## Build and test

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The code is C++20. CI runs the same three commands on Linux and Windows.
