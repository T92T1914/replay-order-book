The numbers below are simulated. Nothing was timed.

<!-- results table begin -->
Times on `simulated` in nanoseconds. Each cell holds the middle of the repeated runs, with the lowest and the highest run in parentheses. For an even number of runs the middle is the lower of two. The range is not the 95 percent interval of a percentile within a run, which `results/simulated/summary.json` holds for every run.

| Setting | Runs | Time | p50 | p99 | p99.9 | max |
| --- | --- | --- | --- | --- | --- | --- |
| `open` | 5 | service | 53.0 (51.5 to 55.5) | 973.0 (935.0 to 1,007.0) | 1,024.5 (991.5 to 1,044.0) | 1,024.5 (991.5 to 1,044.0) |
| `open` | 5 | response | 4,957.0 (4,265.0 to 10,971.0) | 14,676.0 (10,043.5 to 17,945.0) | 14,828.5 (10,340.5 to 18,225.5) | 14,828.5 (10,340.5 to 18,225.5) |
| `open` | 5 | response without pauses | 4,957.0 (4,265.0 to 10,971.0) | 14,676.0 (10,043.5 to 17,945.0) | 14,828.5 (10,340.5 to 18,225.5) | 14,828.5 (10,340.5 to 18,225.5) |
| `open` | 5 | predicted response | 2,875.5 (1,332.5 to 5,357.0) | 9,098.5 (3,612.5 to 12,197.0) | 9,317.0 (3,879.0 to 12,557.5) | 9,317.0 (3,879.0 to 12,557.5) |
| `open` | 5 | runs with the prediction inside the measured interval | 0 of 5 | 0 of 5 | 0 of 5 | |
| `saturated` | 5 | service | 54.5 (54.0 to 56.5) | 950.0 (933.5 to 1,003.0) | 1,040.0 (1,006.0 to 1,041.0) | 1,040.0 (1,006.0 to 1,041.0) |

`saturated` took 5,385,682 (5,338,245 to 5,679,519) messages a second.

Other programs used 3 to 6 percent of the machine's processor time during a run.

The offset between the clocks of the two processors, book minus handler, lies between -4.5 and 7.0 nanoseconds. Every response time contains it, and it is not subtracted.

While another program or an interrupt had the processor of a thread, messages waited. The next table gives the percentage of a run in which each thread had its processor, for the lowest and the highest run. A pause is a wait of more than 10 microseconds in which a message was due, the one before it was done and the book thread had not taken it. The rows without pauses set each of these waits to the median wait of the run and keep every other wait and every service time as measured, so a pause inside a book update stays in them.

| Setting | Handler thread | Book thread | Pauses |
| --- | --- | --- | --- |
| `open` | 100.00 to 100.00 | 98.99 to 99.79 | 0 (0 to 0) |
| `saturated` | 100.00 to 100.00 | 98.99 to 99.79 | not counted without a schedule |
<!-- results table end -->
