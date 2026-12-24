# Full day book comparison

The reference book and the fast book held the same state after every message of one stock on one Nasdaq sample day. The replay ran on one thread on December 16, 2026. On December 23, 2026 it ran twice more, once on one thread and once with the parser on a second thread and the lock free queue between the parser and the books. All three replays gave the counts below.

## What was read

1. File: `01302020.NASDAQ_ITCH50.gz` from https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/, 5,597,158,940 bytes, md5 `baa0a7dfbf4384841a01594cd931e5c0`. The directory lists an md5sum file for it, but the server answered 404 for that file. The md5 was therefore computed from the download, and the size matches the Content-Length the server gave.
2. The file holds 423,285,709 frames, counting any zero length end marker. They followed the two byte big endian length that the BinaryFILE specification, version 1.00, section 1.1, describes, and the file ended on a frame boundary.
3. Stock: AAPL, stock locate code 13, taken from its stock directory message. `scripts/fetch_itch.py` kept the 2,008,973 messages that carry that code. The slice was cut on December 16, has the md5 `58810f05baaccc887254d4737bf15ee3`, and served all three replays.

## What was checked

`tools/replay_compare.cpp` compared the result and the whole visible state of both books after each message.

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

## One thread against two

For each replay the tool folds the result and the state of the fast book after every message into one hash of 64 bits. Replays that pass through different states end with different hashes, unless the hash collides. The first version of the tool, used on December 16, had no hash.

| Replay on December 23, 2026 | Mismatches | Book hash |
|---|---|---|
| One thread | 0 | `733d0fba82725911` |
| Two threads, queue of 1,024 elements | 0 | `733d0fba82725911` |

## Builds

1. December 16: `tools/replay_compare.cpp` as first committed on top of 00a8c38, the head of pull request 2 that became c24d5d1 on `main`, built with `cl /std:c++20 /O2 /W4 /WX`. `scripts/fetch_itch.py` from the same commit cut the slice.
2. December 23: commit 85ce889, built with CMake in Release with `cl` 19.44.35228.

## Limits

1. One stock on one day. Other stocks and days may hold cases this one does not.
2. This checks that the two books agree and that the replay through the queue matches the one without it. It says nothing about speed.
3. Both builds used `cl`. No GCC or Clang build of the tool has read the recorded day. CI runs GCC and Clang builds of it on a synthetic slice only.
4. All three replays ran on one Windows machine, and the replay through the queue ran once. Their run times are not measurements.
