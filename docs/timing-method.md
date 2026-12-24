# Timing method

`tools/latency.cpp` measures how long each message of an ITCH slice takes from its intended arrival to the updated book. This document says what is stamped, how the load is set, and what the stamps leave out. The harness computes no percentile of either time. It saves the raw stamps and a record of the run.

## What runs

Two threads run, each pinned to one logical processor. The handler thread parses a message and pushes it into the queue of `include/rob/spsc_queue.hpp`. The book thread pops it and applies it to the fast book. Neither thread sleeps. A thread with nothing to do reads its condition again after a `pause` instruction.

The whole slice is read into memory and checked before the run, so no file access falls inside it. When the run starts at a later time of day, the book thread first applies every earlier message without timing it.

## The three stamps

1. **Intended** is the time the schedule gives the message. The handler writes it into the queue element.
2. **Dequeued** is read by the book thread after it has moved the element out of the queue.
3. **Updated** is read by the book thread after the book has applied the message.

Service time is updated minus dequeued. It covers the book and one reading of the clock. Response time is updated minus intended. It covers any lateness of the handler, the parsing, the time in the queue and the book.

## The three modes

1. **Open.** Message i is due at `t0 + i / rate`, whatever happened to the messages before it.
2. **Paced.** A message is due at its own ITCH timestamp, counted from the first message of the run and divided by a stated speed up. The bursts of the recorded day stay in place.
3. **Saturated.** There is no schedule. The handler pushes each message as soon as the last one is in the queue. A message has no intended time here, so the run gives throughput and service time and no response time.

In the open and paced modes the handler never skips a message when it is late, and it writes the time the message was due rather than the time it was sent. A harness that starts the clock when it sends hides the wait that a slow receiver caused. The documentation of wrk2 calls this error coordinated omission, because the sender in effect coordinates with the receiver and stops measuring while the receiver is slow [1]. `scripts/test_run_latency.py` asks for one message a nanosecond, far more than the handler can send, and checks that the intended times keep that spacing and that the last message shows the whole delay.

## The clock

The harness reads the time stamp counter with `rdtscp` followed by `lfence`. `rdtscp` waits until earlier instructions have executed, and `lfence` keeps later ones from starting before the counter was read. The stores of earlier instructions may still wait in the store buffer at that point, so a small part of their cost can fall after a stamp. The harness refuses this clock on a processor that does not report an invariant counter.

`--clock os` reads `std::chrono::steady_clock` instead. In the Microsoft library that is `QueryPerformanceCounter` [2], which Microsoft recommends over reading the counter directly [3]. The same page gives it a fixed frequency of 10 MHz on some newer versions of Windows. A step is then 100 ns, a coarse unit for one book update, so the time stamp counter is the default here. The record names the clock of each run.

Four properties of the clock go into every record.

1. **Rate.** `ticks_per_ns` compares the clock with `steady_clock` before and after the run. The schedule needs the rate earlier, so it uses a first estimate over a tenth of a second, which the record holds as `schedule_ticks_per_ns`.
2. **Step.** A counter can report a rate of several ticks a nanosecond and still advance many ticks at a time. The record holds the largest number of ticks that divides every one of a million timings of an empty block. No interval can be resolved more finely than this. Where the steps differ from each other by a tick, the number comes out as 1 and says little.
3. **Overhead.** The same million empty blocks are timed on the book processor, and the record holds their minimum and their median. The overhead is not subtracted from any stamp.
4. **Offset between the processors.** The intended time comes from the handler's processor and the other two stamps from the book's. The two threads exchange 100,000 round trips. A stamp the book thread takes must lie between the two the handler takes around it, so each round trip bounds the offset from both sides without assuming that the two directions take equally long. The record holds the tightest bounds, widened on each side because every stamp is rounded down to a step. The width added is the smallest timing of an empty block above zero, which is never shorter than a step. The record holds it as `clock_rounding_ticks`. A response time compares stamps of two processors, so every one of them is uncertain by this offset. A service time is not.

A run is refused if the book thread's clock runs backward or a message is taken before it was due by more than the offset and that rounding allow.

## The record

`scripts/run_latency.py` starts the harness and writes `results/<machine>/<run>.json`. The record holds the mode and rate, the stock locate code, the queue capacity, the number of messages that found the queue full, the processors used and whether they share a physical core, the processor name, operating system, power state, isolated processors, process priority, compiler, flags, allocator and git revision. It also holds how much the rest of the machine interfered.

1. `others_busy_fraction` is the share of the machine's processor time that other processes and interrupts used while the messages ran. The system counts this time in coarse steps, 15.6 ms long on the Windows machine used here, so the share is rough for a run of less than a second.
2. `handler_on_cpu_fraction` and `book_on_cpu_fraction` are the shares of the run in which each thread had its processor. Pinning keeps a thread on one processor and does not keep other programs off it. While another program or an interrupt has the processor, messages wait, and the longest times of a run can come from that alone. The driver records every run whatever these shares are.

On Linux the second pair comes from the processor time clock of the thread. On Windows it is the ratio of `QueryThreadCycleTime` to the time stamp counter. Microsoft says that the timer behind the function differs between processors and warns against converting its cycles to time [4]. On the Ryzen 7 7800X3D used here, a spinning thread was timed 16 times on December 23, 2026 while other programs and interrupts took between 2 and 78 percent of its processor. The ratio agreed with the gaps the thread saw in the counter to 0.3 percentage points each time, so the function counts in ticks of that counter there. The program of this comparison is not part of the repository. Where a share comes out above 1.01, the two do not count in one unit and the record holds no share.

The revision is read at every build. It is the last commit that changed a file the harness is built from, which are `CMakeLists.txt` and the folders `cmake`, `include` and `tools`. The script refuses a harness that does not know its commit, that is not a Release build, or whose files had uncommitted changes when it was built. `--any-build` lifts this for tests, and the record still says what the build was.

The script never overwrites an earlier run. After a plan that stopped, `--resume` skips the runs that are recorded and makes the missing ones. It refuses to go on if the build, the slice, the stock or the state of the machine differs from the recorded runs.

The stamps are four little endian 64 bit words for each message: index, intended, dequeued and updated, in clock ticks. The intended stamp of a saturated run is 0. The stamps hold no message content, but those of a paced run repeat the spacing of the recorded timestamps, so the files stay out of the repository. The record holds their md5.

Every run ends with a check of the book. Its final state must hash to the same value as a replay of the same messages on one thread, or the run is refused. A slice in which no timed message changes the book is refused as well, since it most likely belongs to another stock.

## What the stamps do not cover

There is no network card, no kernel and no network in the path. The messages lie in memory in order. The book holds one symbol.

The measurement has costs of its own, and none of them is subtracted. For each message the book thread reads the clock twice and writes 32 bytes of stamps. This lowers the throughput of a saturated run and lengthens the waits behind a busy book. In the open and paced modes the handler also reads the clock at least once for each message. A saturated run does without that, so an open run may not keep up with the rate a saturated run reaches. A waiting book thread notices a message up to one `pause` late, and a waiting handler notices the due time up to one `pause` and one reading of the clock late. The arrays of price levels start empty and move to larger memory as they grow. In a run that starts with the day this falls inside timed messages.

## Sources

Read on December 23, 2026.

1. wrk2 README, https://github.com/giltene/wrk2
2. Microsoft STL, `steady_clock` in `__msvc_chrono.hpp`, https://github.com/microsoft/STL/blob/main/stl/inc/__msvc_chrono.hpp
3. Microsoft, Acquiring high resolution time stamps, https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps
4. Microsoft, QueryThreadCycleTime, https://learn.microsoft.com/en-us/windows/win32/api/realtimeapiset/nf-realtimeapiset-querythreadcycletime
