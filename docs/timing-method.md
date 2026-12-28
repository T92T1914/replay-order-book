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

`scripts/run_latency.py` starts the harness and writes `results/<machine>/<run>.json`. The record holds the mode and rate, the queue capacity, the number of messages that found the queue full, the processors used and whether they share a physical core, the processor name, operating system, power state, isolated processors, process priority, compiler, flags, allocator and git revision. It also holds how much the rest of the machine interfered.

1. `others_busy_fraction` is the share of the machine's processor time that other processes and interrupts used while the messages ran. The system counts this time in coarse steps, 15.6 ms long on the Windows machine used here, so the share is rough for a run of less than a second.
2. `handler_on_cpu_fraction` and `book_on_cpu_fraction` are the shares of the run in which each thread had its processor. Pinning keeps a thread on one processor and does not keep other programs off it. While another program or an interrupt has the processor, messages wait, and the longest times of a run can come from that alone. The shares do not show a program on the second logical processor of the same core. It slows the thread without taking its processor away. The driver records every run whatever these shares are.

These shares and `ticks_per_ns` are rounded in the record, to 3 decimals for the first, 5 for the other two and 9 for `ticks_per_ns`. Each is a ratio of two counts of clock steps taken over the run. With 12 digits the first gave back the length of the run to one step of the system clock, and the others left only some lengths possible. The length of a paced run is close to the time between two Nasdaq timestamps. The runs of the recorded day were made before this rule, and their records were rounded on December 28, 2026, before they were published.

On Linux the second pair comes from the processor time clock of the thread. On Windows it is the ratio of `QueryThreadCycleTime` to the time stamp counter. Microsoft says that the timer behind the function differs between processors and warns against converting its cycles to time [6]. On the Ryzen 7 7800X3D used here, a spinning thread was timed 16 times on December 23, 2026 while other programs and interrupts took between 2 and 78 percent of its processor. The ratio agreed with the gaps the thread saw in the counter to 0.3 percentage points each time, so the function counts in ticks of that counter there. The program of this comparison is not part of the repository. Where a share comes out above 1.01, the two do not count in one unit and the record holds no share.

The record names the messages it timed by the date and the name of the Nasdaq file, the slice and its md5, the stock locate code, and the numbers of the first and the last message, counted from 1 in the slice. It holds no Nasdaq timestamp, because no terms that allow republishing them were found. The date and the file name come from the record that `scripts/fetch_itch.py` writes beside a slice, and `scripts/run_latency.py` refuses a slice without one.

`scripts/run_latency.py` also holds the list of fields a record may have. It refuses a harness that reports any other, since an older build reports two of the timestamps. `scripts/check_results.py` refuses a record with a field that is not on the list, and one that does not name its messages.

A run over part of the day has the start and the end of that window in its name. Its first message is therefore the first one at or after the start, and its last message the last one before the end. In a busy minute that places both within a small fraction of a second. The record gives no closer time for the two and no time for the messages between them.

The revision is read at every build. It is the last commit that changed a file the harness is built from, which are `CMakeLists.txt` and the folders `cmake`, `include` and `tools`. The script refuses a harness that does not know its commit, that is not a Release build, or whose files had uncommitted changes when it was built. `--any-build` lifts this for tests, and the record still says what the build was.

The script never overwrites an earlier run. After a plan that stopped, `--resume` skips the runs that are recorded and makes the missing ones. It refuses to go on if the build, the slice, the stock or the state of the machine differs from the recorded runs.

The stamps are four little endian 64 bit words for each message: index, intended, dequeued and updated, in clock ticks. The intended stamp of a saturated run is 0. The stamps hold no message content, but those of a paced run repeat the spacing of the recorded timestamps, so the files stay out of the repository. The record holds their md5. The section on the release says which of them can be published.

Every run ends with a check of the book. Its final state must hash to the same value as a replay of the same messages on one thread, or the run is refused. A slice in which no timed message changes the book is refused as well, since it most likely belongs to another stock.

## The runs of the recorded day

The runs of the AAPL messages of January 30, 2020 follow six rules. The cores were chosen on December 26, 2026 and the other rules were written down on December 25, all before the first run. The script that applies the rules for the rates and the start of a round is not part of the repository.

1. **Settings.** There are six, or fewer when two of the rates come out equal. The open mode runs at three rates. The paced mode runs from 09:30 to 09:31 at the recorded speed and from 09:30 to 10:30 at 100 times that speed. The saturated mode has no schedule.
2. **Rates.** One rate is 100,000 messages a second. The other two are a tenth and a half of the middle throughput of three saturated probe runs, each rounded down to one significant digit. The probe runs are made once, at the start of the first round, and are not recorded.
3. **Rounds.** One round runs every setting once, and there are six rounds. A slow spell of the machine then does not fall on all runs of one setting.
4. **Start of a round.** A round starts only when two games that keep the processor busy are closed, the whole machine was less than 20 percent busy over five seconds, and each logical processor of the two cores that run the threads was less than 10 percent busy over the next five. The load is not checked again during a round, so a program that wakes up in the middle of one is part of its results.
5. **Cores.** The handler thread runs on logical processor 8 and the book thread on logical processor 12, which belong to the fifth and the seventh of the eight physical cores. On December 26, 2026, with no game open, the load of all 16 logical processors was read over 20 windows of five seconds. The second and the third core, which an earlier plan used, never met the 10 percent limit of rule 4, while the whole machine was 10 to 23 percent busy. The fifth and the seventh met it in 14 of the 20 windows, more often than any other pair.
6. **Kept runs.** Every run that passes the checks of the harness is kept, however slow it was. A run that fails them is made again after a new look at the machine.

## The figures

`scripts/check_results.py` computes every figure from the stamps. With `--write` it stores them in `results/<machine>/summary.json` and in the results table of the README. With `--check` it computes them again and fails when a stored figure, a record or a file of stamps does not agree, or when stamps are missing. It also fails when the runs of one setting differ in anything a repeat should keep, when the runs of one machine come from different builds, slices or states of the machine, and when a run came from a build that the driver refuses. A time outside the results table, in the README or in a document under `results/`, fails the check as well, because nothing would recompute it. That search finds digits before a unit from ns to seconds and nothing else. The table also gives the bounds of the clock offset, how much processor time other programs took during the runs, the share of the runs in which each thread had its processor, and the number of pauses, since nothing keeps other programs off the machine. The section on pauses says what counts as one.

A percentile p of n messages is the value of rank ceil(n p) in sorted order. The interval, the range over runs and the maximum are reported as follows.

1. **The interval within a run.** The 95 percent interval of a percentile runs between two ranks taken from the binomial distribution with n and p [4]. It assumes nothing about the shape of the distribution, which suits latencies with a long tail. It does assume that the messages are independent of each other.
2. **The range over repeated runs.** Messages that wait behind the same slow one are not independent, so the interval within a run can be too narrow. Each setting therefore runs at least five times and six by default, and the table gives the middle, the lowest and the highest value. The middle is taken for each percentile on its own. If the runs are independent and alike, the range over k of them holds the median over all possible runs with a probability of 1 - 2^(1 - k), which is 93.8 percent for five and 96.9 percent for six.
3. **The maximum** is one observation and has no interval.

## The prediction

The book thread takes one message at a time in order, so it is a queue with one server. Lindley's recursion [5] gives the response time of such a queue from the arrivals and the service times alone. A message starts when it has arrived and the one before it is done. `scripts/predict_response.py` applies it to the intended times and the measured service times. Nothing in it is fitted, and it was committed before any run on the recorded day.

The service times come from the same run as the measured response times, so the prediction is no forecast. It says how much of the response time follows from the service times and the schedule alone. The recursion knows nothing of the parser, the handoff between the processors or the work of the book thread between two messages, so apart from the clock offset and the rounding of the stamps it cannot lie above the measurement. A delay in one of those parts also holds back every message that waits behind it, and the gap can therefore be far larger than the delay.

For each run the summary says whether the predicted percentile lies below, inside or above the 95 percent interval of the measured one. The results table counts the runs where it lies inside.

## Pauses

In every run on the recorded day that has a schedule, the prediction came out below the measured interval at p50, p99 and p99.9. The search for the cause was added on December 28, 2026, after these figures were known. It was made for these runs and is no prediction.

The recursion leaves out one wait of each message, the time from when the message is due and the one before it is done until the book thread takes it. With this wait added to each service time, the recursion gives the measured response times back exactly. `scripts/check_results.py` counts each such wait of more than 10 µs as a pause. It then sets every pause to the median wait of its run, keeps all other waits as measured and runs the recursion again. The results table gives the outcome as the response time without pauses.

The limit of 10 µs was chosen with the figures in view. Limits of 2, 5, 20 and 50 µs were therefore tried as well on all 30 runs with a schedule. With each of the five limits, p99 without pauses was at most 5 percent of the measured p99 in every run. At p99.9 the share that remained was up to 65 percent, and in every run it changed by less than one percentage point between the limits. In every run the pauses also added up to less time than the two threads together spent without their processors. These results fit threads that lost their processors to other programs or to interrupts. They do not prove it, because no stamp says which of the two threads paused or what ran in its place.

A pause that falls inside a book update counts as service time. It is therefore part of the prediction and stays in the response time without pauses. In two runs the prediction reaches more than half of the measured p99.9. In the one at 600,000 messages a second three updates took between 2.1 and 5.5 ms, and the next slowest 0.6 ms. The one at 3,000,000 had the lowest measured p99.9 of its setting and spent the smallest share of its time in pauses.

To find out whether the slow updates belong to certain messages, the twelve slowest of each of the 24 runs over the whole day were compared. No message is among them in more than one run, which fits an interruption and not a growing table of the book. In the six runs of the recorded minute at its own speed, two messages are among the seven slowest updates every time, at 11 to 48 µs. There a part of the slow updates does come from the message. The programs of these comparisons are not part of the repository.

## The release

The stamps of the open and the saturated runs can be published, because their schedule says nothing about the recorded day. `scripts/pack_samples.py` runs the check, packs these stamps, and computes the figures of these runs again from the packed files.

The stamps of a paced run repeat the spacing of the Nasdaq timestamps. No terms that allow republishing those were found, so a release holds only the record and the summary statistics of a paced run. Lists of its service times and its predicted response times would give the spacing away too. Where the model has a message arrive before the one ahead of it is done, the time between the two arrivals is the service time of the later message minus the change in the predicted response time. The measured response times give the same up to the short work between two messages. Sorted lists hide less of the spacing the further a run falls behind, because the waits then tend to grow in the order of the messages. The number of pauses and the percentiles and the maximum without them hold no list and no sum. The summary of a paced run also leaves out the sums of its times, which it holds for the other runs. No figure uses them, and one can give the length of the schedule back. If in the model every message arrives before the one ahead of it is done, the sum of the service times minus the predicted response time of the last message is the time from the first arrival to the last. That is the time between two Nasdaq timestamps divided by the speed up. Where the last message has the longest predicted response time, that time is the maximum, which the summary does hold.

A reader of the release therefore cannot recompute the figures of the paced runs. `--check` fails when their stamps are missing. With `--allow-missing-paced` it takes their figures from `summary.json`, checks that the results table follows from them, and prints how many runs it did not recompute. A wrong figure of a paced run passes this form of the check when the table agrees with it, and so does a wrong interval, which the table does not show. Only the check with all stamps rules that out.

## What the stamps do not cover

There is no network card, no kernel and no network in the path. The messages lie in memory in order. The book holds one symbol.

The measurement has costs of its own, and none of them is subtracted. For each message the book thread reads the clock twice and writes 32 bytes of stamps. This lowers the throughput of a saturated run and lengthens the waits behind a busy book. In the open and paced modes the handler also reads the clock at least once for each message. A saturated run does without that, so an open run may not keep up with the rate a saturated run reaches. A waiting book thread notices a message up to one `pause` late, and a waiting handler notices the due time up to one `pause` and one reading of the clock late. The arrays of price levels start empty and move to larger memory as they grow. In a run that starts with the day this falls inside timed messages.

## Sources

Read on December 23, 2026, except the two papers, of which only the abstract of the first and the bibliographic record of the second were read.

1. wrk2 README, https://github.com/giltene/wrk2
2. Microsoft STL, `steady_clock` in `__msvc_chrono.hpp`, https://github.com/microsoft/STL/blob/main/stl/inc/__msvc_chrono.hpp
3. Microsoft, Acquiring high resolution time stamps, https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps
4. C. Ialongo, Confidence interval for quantiles and percentiles, Biochemia Medica 29(1), 2019, https://doi.org/10.11613/bm.2019.010101
5. D. V. Lindley, The theory of queues with a single server, Mathematical Proceedings of the Cambridge Philosophical Society 48(2), 1952, https://doi.org/10.1017/S0305004100027638
6. Microsoft, QueryThreadCycleTime, https://learn.microsoft.com/en-us/windows/win32/api/realtimeapiset/nf-realtimeapiset-querythreadcycletime
