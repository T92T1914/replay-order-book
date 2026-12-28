# Replay order book

Replay order book is a study of data structures and measurement in C++20. It builds a limit order book, the record of an instrument's resting buy and sell orders by price, from a replayed public market data feed. It is not a trading system. The parser, the books, the lock free queue that connects them and the harness that times them are written and tested. So is a packet path that recovers lost packets. The harness has timed 36 runs of the AAPL messages of January 30, 2020 on one desktop PC, and the table under step 5 holds the results. In the runs with a schedule, nearly all of the response time at p99 is waiting before the book thread takes a message, and little of it is work of the book.

## Status

The work follows six steps in order, and all six are done.

| Step | State |
| --- | --- |
| 1. Data terms | Done |
| 2. Feed parser | Done |
| 3. Two books compared | Done |
| 4. Lock free queue | Done |
| 5. Timing harness | Done |
| 6. Write up of measured results | Done |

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

`scripts/run_latency.py` starts the harness and records the machine. `scripts/check_results.py` computes p50, p99 and p99.9 with their intervals from the raw stamps, and its check mode computes them again and fails when a stored figure differs. `scripts/predict_response.py` predicts the response time from the service times and the schedule with Lindley's recursion, so the measurement can be held against a model. `scripts/pack_samples.py` packs the stamps for a release without those of the paced runs, which repeat the spacing of the Nasdaq timestamps.

The runs were made on December 26 and 27, 2026 on a desktop PC with an AMD Ryzen 7 7800X3D under Windows 11, with a Release build of Microsoft's C++ compiler. The record of each run gives the version and the flags. Both threads ran below normal priority, and other programs stayed open. The first of the six rounds ran on December 26 and the other five within a quarter of an hour on December 27, so the range over the runs says little about how the PC differs from day to day. The harness was built at commit 7092aa5, and the only later change to it is in how it reads the stock locate from the command line. The rules for the runs were written down before the first one and are in [`docs/timing-method.md`](docs/timing-method.md).

Six settings ran six times each. An `open` run sends messages at the rate per second in its name. A `paced` run keeps the recorded spacing of a window of the day, sped up by the factor in its name, and `093000-103000` stands for the window from 09:30 to 10:30. A `saturated` run goes as fast as the queue takes the messages, so it has no response time. The rest of a name gives the clock, the capacity of the queue and the logical processors of the parser and of the book.

<!-- results table begin -->
Times on `ryzen-7800x3d-windows` in nanoseconds. Each cell holds the middle of the repeated runs, with the lowest and the highest run in parentheses. For an even number of runs the middle is the lower of two. The range is not the 95 percent interval of a percentile within a run, which `results/ryzen-7800x3d-windows/summary.json` holds for every run.

| Setting | Runs | Time | p50 | p99 | p99.9 | max |
| --- | --- | --- | --- | --- | --- | --- |
| `open-100000-tsc-q1024-cpu8-12` | 6 | service | 120.0 (120.0 to 130.0) | 600.0 (580.0 to 630.0) | 940.0 (910.0 to 1,010.0) | 582,610.0 (525,099.0 to 5,073,836.9) |
| `open-100000-tsc-q1024-cpu8-12` | 6 | response | 287.4 (280.2 to 297.4) | 1,791,964.3 (1,021,854.2 to 2,051,841.6) | 5,289,764.4 (4,629,309.5 to 9,455,154.1) | 9,408,140.0 (5,636,454.2 to 16,354,408.4) |
| `open-100000-tsc-q1024-cpu8-12` | 6 | response without pauses | 280.5 (275.5 to 291.7) | 897.6 (889.5 to 1,027.6) | 5,864.6 (5,584.1 to 7,849.9) | 582,710.0 (525,255.7 to 5,073,976.4) |
| `open-100000-tsc-q1024-cpu8-12` | 6 | predicted response | 120.0 (120.0 to 130.0) | 600.0 (580.0 to 630.0) | 1,010.0 (960.0 to 1,170.0) | 582,610.0 (525,099.0 to 5,073,836.9) |
| `open-100000-tsc-q1024-cpu8-12` | 6 | runs with the prediction inside the measured interval | 0 of 6 | 0 of 6 | 0 of 6 | |
| `open-3000000-tsc-q1024-cpu8-12` | 6 | service | 70.0 (60.0 to 70.0) | 450.0 (420.0 to 510.0) | 720.0 (700.0 to 730.0) | 491,548.5 (453,997.8 to 1,507,035.8) |
| `open-3000000-tsc-q1024-cpu8-12` | 6 | response | 208.3 (206.7 to 215.7) | 1,302,447.3 (211,598.2 to 4,194,325.5) | 4,715,537.0 (492,355.4 to 5,479,193.1) | 5,065,384.7 (696,623.6 to 5,690,005.1) |
| `open-3000000-tsc-q1024-cpu8-12` | 6 | response without pauses | 205.0 (203.6 to 212.9) | 5,002.5 (3,627.7 to 78,494.9) | 347,204.5 (284,479.9 to 1,107,119.2) | 495,444.4 (456,470.7 to 1,507,487.0) |
| `open-3000000-tsc-q1024-cpu8-12` | 6 | predicted response | 70.0 (60.0 to 70.0) | 813.3 (740.0 to 24,254.0) | 310,082.9 (260,197.3 to 1,052,806.1) | 491,548.5 (453,997.8 to 1,507,122.5) |
| `open-3000000-tsc-q1024-cpu8-12` | 6 | runs with the prediction inside the measured interval | 0 of 6 | 0 of 6 | 0 of 6 | |
| `open-600000-tsc-q1024-cpu8-12` | 6 | service | 80.0 (80.0 to 90.0) | 510.0 (500.0 to 550.0) | 790.0 (780.0 to 800.0) | 653,251.2 (551,899.5 to 5,469,673.6) |
| `open-600000-tsc-q1024-cpu8-12` | 6 | response | 254.3 (239.3 to 262.1) | 1,148,494.2 (900,620.4 to 2,726,938.6) | 4,762,472.3 (4,677,918.7 to 5,063,914.0) | 5,399,921.1 (5,296,263.2 to 6,471,742.9) |
| `open-600000-tsc-q1024-cpu8-12` | 6 | response without pauses | 248.8 (235.7 to 255.7) | 823.1 (795.5 to 1,057.2) | 89,908.0 (6,497.7 to 2,780,304.2) | 653,411.4 (551,919.5 to 5,469,693.6) |
| `open-600000-tsc-q1024-cpu8-12` | 6 | predicted response | 80.0 (80.0 to 90.0) | 550.0 (520.0 to 590.0) | 85,462.9 (1,070.0 to 2,722,952.8) | 653,251.2 (551,899.5 to 5,469,673.6) |
| `open-600000-tsc-q1024-cpu8-12` | 6 | runs with the prediction inside the measured interval | 0 of 6 | 0 of 6 | 0 of 6 | |
| `paced-100x-093000-103000-tsc-q1024-cpu8-12` | 6 | service | 150.0 (150.0 to 160.0) | 820.0 (770.0 to 860.0) | 1,390.0 (1,320.0 to 1,480.0) | 891,985.3 (404,446.9 to 8,335,842.8) |
| `paced-100x-093000-103000-tsc-q1024-cpu8-12` | 6 | response | 376.4 (371.0 to 392.1) | 1,142,277.2 (570,550.2 to 1,496,958.0) | 4,822,688.1 (4,508,879.1 to 5,110,615.2) | 9,934,581.6 (9,443,862.0 to 15,884,848.0) |
| `paced-100x-093000-103000-tsc-q1024-cpu8-12` | 6 | response without pauses | 366.2 (360.2 to 379.3) | 10,153.3 (9,655.9 to 11,062.8) | 16,411.7 (16,179.6 to 25,015.4) | 894,046.0 (404,676.9 to 8,336,431.8) |
| `paced-100x-093000-103000-tsc-q1024-cpu8-12` | 6 | predicted response | 180.0 (177.4 to 190.0) | 8,280.1 (7,690.1 to 9,142.5) | 13,850.2 (13,270.2 to 21,690.4) | 893,726.0 (404,446.9 to 8,336,062.5) |
| `paced-100x-093000-103000-tsc-q1024-cpu8-12` | 6 | runs with the prediction inside the measured interval | 0 of 6 | 0 of 6 | 0 of 6 | |
| `paced-1x-093000-093100-tsc-q1024-cpu8-12` | 6 | service | 200.0 (200.0 to 210.0) | 1,590.0 (1,500.0 to 1,650.0) | 2,710.0 (2,580.0 to 3,070.1) | 39,920.7 (13,330.2 to 1,759,280.1) |
| `paced-1x-093000-093100-tsc-q1024-cpu8-12` | 6 | response | 5,155.6 (5,043.4 to 5,555.1) | 742,284.1 (461,109.6 to 4,252,234.7) | 4,751,146.8 (3,834,728.3 to 11,853,820.4) | 9,213,733.3 (5,104,048.8 to 15,562,436.3) |
| `paced-1x-093000-093100-tsc-q1024-cpu8-12` | 6 | response without pauses | 4,856.0 (4,760.1 to 5,175.6) | 22,182.8 (21,443.0 to 22,909.0) | 33,666.1 (26,150.4 to 45,664.4) | 50,530.9 (30,284.6 to 1,760,400.2) |
| `paced-1x-093000-093100-tsc-q1024-cpu8-12` | 6 | predicted response | 3,960.1 (3,890.1 to 4,220.1) | 19,290.3 (18,470.3 to 19,850.3) | 29,260.5 (22,820.4 to 43,310.7) | 46,990.8 (27,350.5 to 1,760,210.1) |
| `paced-1x-093000-093100-tsc-q1024-cpu8-12` | 6 | runs with the prediction inside the measured interval | 0 of 6 | 0 of 6 | 0 of 6 | |
| `saturated-tsc-q1024-cpu8-12` | 6 | service | 70.0 (60.0 to 70.0) | 390.0 (390.0 to 500.0) | 670.0 (670.0 to 720.0) | 682,311.7 (465,038.0 to 5,299,830.3) |

`saturated-tsc-q1024-cpu8-12` took 6,500,593 (6,165,253 to 6,949,205) messages a second.

Other programs used 4 to 26 percent of the machine's processor time during a run.

An empty timed block took 20.0 nanoseconds at the median of a run, and the clock advances in steps of 10.0 nanoseconds. Every service time contains one reading of the clock, which is not subtracted.

The offset between the clocks of the two processors, book minus handler, lies between -50.0 and 70.0 nanoseconds. Every response time contains it, and it is not subtracted.

While another program or an interrupt had the processor of a thread, messages waited. The next table gives the percentage of a run in which each thread had its processor, for the lowest and the highest run. A pause is a wait of more than 10 microseconds in which a message was due, the one before it was done and the book thread had not taken it. The rows without pauses set each of these waits to the median wait of the run and keep every other wait and every service time as measured, so a pause inside a book update stays in them.

| Setting | Handler thread | Book thread | Pauses |
| --- | --- | --- | --- |
| `open-100000-tsc-q1024-cpu8-12` | 97.26 to 98.24 | 96.77 to 97.57 | 3,213 (3,001 to 4,074) |
| `open-3000000-tsc-q1024-cpu8-12` | 97.14 to 99.06 | 96.83 to 98.48 | 104 (95 to 112) |
| `open-600000-tsc-q1024-cpu8-12` | 97.37 to 98.43 | 96.24 to 97.74 | 601 (563 to 859) |
| `paced-100x-093000-103000-tsc-q1024-cpu8-12` | 97.43 to 98.35 | 96.60 to 97.55 | 1,686 (1,486 to 1,890) |
| `paced-1x-093000-093100-tsc-q1024-cpu8-12` | 97.68 to 98.18 | 96.34 to 97.55 | 167 (140 to 207) |
| `saturated-tsc-q1024-cpu8-12` | 96.24 to 99.24 | 95.46 to 98.46 | not counted without a schedule |
<!-- results table end -->

The prediction missed. In each of the 30 runs with a schedule it lies below the 95 percent interval of the measured response time at p50, p99 and p99.9.

At p50 most of the gap is waits too short to count as pauses. They hold the parsing, the handoff through the queue, the work of the book thread between two messages and the offset between the two clocks, and the stamps do not separate these. Where messages queue, the waits of the ones ahead add up.

At p99 and p99.9 most of the gap is pauses. In each of these runs the two threads together were without their processors for longer than all pauses lasted in total. That fits other programs or interrupts as the cause, but the stamps do not show what ran instead. The search for the cause was added after the figures were known, and [`docs/timing-method.md`](docs/timing-method.md) describes it.

The high percentiles of the response time therefore describe this PC with its other programs open more than they describe the book. In two runs the prediction does reach more than half of the measured p99.9. In the one at 600,000 messages a second three book updates took far longer than all others. The one at 3,000,000 had the lowest measured p99.9 of its setting and spent the smallest share of its time in pauses. In the 24 runs over the whole day no message is among the twelve slowest updates of more than one run, which fits an interruption of these updates as well.

The messages came from memory, so no network card, no network code of the system and no network is part of any time. The book held one stock of one day. No figure comes from the CI machines. The stamps of the 24 `open` and `saturated` runs are attached to [release 1.0.0](https://github.com/T92T1914/replay-order-book/releases/tag/v1.0.0). Those of the 12 `paced` runs repeat the spacing of the Nasdaq timestamps and are not published. With the GitHub CLI, these commands compute the figures of the 24 runs again and take those of the other 12 from `summary.json`:

```
gh release download v1.0.0 --repo T92T1914/replay-order-book --dir data/samples
python scripts/check_results.py --check results --allow-missing-paced
```

### 6. Write up

What was measured, on which machine, and what the results do not show is under step 5. The figure below draws p50, p99 and p99.9 of every run from `results/ryzen-7800x3d-windows/summary.json`, service time beside response time.

<picture>
  <source media="(max-width: 700px)" srcset="docs/figures/latency-narrow.png">
  <img alt="Six panels of p50, p99 and p99.9 on a log axis, one for each setting, with a mark for every run. The service time stays low in all six. In the five settings with a schedule the response time at p99 and p99.9 lies far above it. The setting that runs as fast as the queue takes the messages has no response time." src="docs/figures/latency-wide.png">
</picture>

Each bar is the 95 percent interval of a percentile within one run, and most are smaller than their mark. Messages that wait behind the same slow one are not independent, so a bar can be too narrow. The maximum is not drawn, since it is one observation without an interval. The pauses described under step 5 are part of the response time shown here. The same figure is in SVG in [`docs/figures`](docs/figures).

`scripts/draw_figure.py` draws it with matplotlib and Inter. `python scripts/draw_figure.py --check` needs neither, and fails when the summary, the script or a picture differs from the receipt in `docs/figures/latency.json`. CI runs that comparison as a test.

## Packet path

A market data feed arrives in network packets, and a packet can be lost, repeated or overtaken by a later one. Nasdaq's MoldUDP64 protocol numbers every message, so a receiver can notice a gap and ask for the missing messages again. This part of the project puts that protocol in front of the parser.

`include/rob/moldudp64.hpp` builds and reads the packets. The receiver in `include/rob/mold_receiver.hpp` hands each message on once and in order, holds packets that arrive ahead of a gap, up to 1 MiB by default, and requests what is missing from a rewind server. [`docs/packet-path.md`](docs/packet-path.md) lists each way the sequence can break, what the receiver does and the test that covers it.

`tests/packet_replay_test.cpp` sends a synthetic stream of 500 messages through the packet path under 1,000 seeds of lost, repeated and delayed packets, and requires each run to end with the book hash of the single thread replay. It also runs 20 seeds through UDP sockets on 127.0.0.1. Two further builds each break one line of the receiver, and their tests pass only when a seeded replay ends with a different book.

On December 24, 2026 the AAPL messages went through the packet path inside one process in five runs, with loss rates from 0.1 to 10 percent and, in one run, repeated and delayed packets as well. Each ended with the book hash of the single thread replay and no mismatch between the two books. [`results/packet-recovery.md`](results/packet-recovery.md) has the rates, seeds and counts.

The receiver can also read a second line that carries the same packets, taking whichever copy of a message comes first. It can also wait a set time before it asks for a missing message, in case the other copy is only late. On December 26, 2026 the AAPL messages went over two simulated lines at the same five sets of rates, with and without that wait, and all ten runs ended with the same book hash and no mismatch. In the run with late packets, the wait cut the requests from 17 to 2. At 10 percent loss it raised them from 453 to 517, against 5,269 with one line. Nothing left the machine, and the packet path is not timed.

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
