# Full day book comparison

On December 16, 2026 I replayed one stock from one Nasdaq sample day through the reference book and the fast book and compared them after every message. The two books agreed on every message.

## What was read

1. File: `01302020.NASDAQ_ITCH50.gz` from https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/, 5,597,158,940 bytes, md5 `baa0a7dfbf4384841a01594cd931e5c0`. The directory lists an md5sum file for it, but the server answered 404 for that file, so the md5 is the one I computed and the size matches the Content-Length the server gave.
2. The file holds 423,285,709 frames, counting any zero length end marker. They followed the two byte big endian length that the BinaryFILE specification, version 1.00, section 1.1, describes, and the file ended on a frame boundary.
3. Stock: AAPL, stock locate code 13, taken from its stock directory message. `scripts/fetch_itch.py` kept the 2,008,973 messages that carry that code.

## What was checked

`tools/replay_compare.cpp` and `scripts/fetch_itch.py` as first committed on top of 00a8c38, the head of pull request 2 that became c24d5d1 on `main`, built with `cl /std:c++20 /O2 /W4 /WX`, replayed the slice. After each message it compared the result and the whole visible state of both books.

| Count | Value |
|---|---|
| Messages replayed | 2,008,973 |
| Changed the book | 1,993,352 |
| Not about the book | 15,621 |
| Rejected | 0 |
| Parse errors | 0 |
| Mismatches between the books | 0 |
| Most bid levels at one time | 4,264 |
| Most ask levels at one time | 1,282 |
| Most live orders at one time | 30,275 |

The 15,621 messages that did not concern the book are the types the parser does not model (`H`, `I`, `L`, `P`, `Q`, `R`, `Y`). Their counts in the slice are H 1, I 450, L 52, P 15,114, Q 2, R 1 and Y 1, which add up to 15,621.

## Limits

1. One stock on one day. Other stocks and days may hold cases this one does not.
2. This checks that the two books agree. It says nothing about speed.
3. The books were built here with `cl` only. The CMake and GCC builds of these tools have not run on this machine.
4. The replay ran once on one machine and its run time is not a measurement.
