# Changelog

## 1.0.0, December 28, 2026

The first version.

1. A parser for the add, execute, cancel, delete and replace messages of Nasdaq TotalView-ITCH 5.0.
2. A fast book and a reference book for one stock, compared after every message. They agreed on all 2,008,973 AAPL messages of January 30, 2020.
3. A lock free queue for one producer and one consumer, with its memory ordering written down and a ThreadSanitizer job.
4. A timing harness and 36 recorded runs on one desktop PC, with a results table and a figure. In all 30 runs with a schedule, the predicted response time at p50, p99 and p99.9 lies below the 95 percent interval of the measured one.
5. A MoldUDP64 packet path that detects gaps and requests lost messages from a rewind server, over one line or two.

The release holds the raw stamps of the 24 `open` and `saturated` runs. The stamps of the 12 `paced` runs repeat the spacing of the Nasdaq timestamps and are not part of it. The repository stores no Nasdaq data, the packet path is not timed, and the timing figures describe one PC with other programs open.
