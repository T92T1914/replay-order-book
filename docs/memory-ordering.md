# Memory ordering of the queue

`include/rob/spsc_queue.hpp` passes elements from one producer thread to one consumer thread through a ring of slots, without a lock. The slots are ordinary memory. Two atomic indices decide which thread may touch a slot, and the memory order of the operations on those indices is what makes each handover safe. This document lists every atomic operation in the queue, the order it uses and the reason.

## The two indices

`tail` counts the elements the producer has published. `head` counts the elements the consumer has released. Both only grow. The slot of an element is its count modulo the capacity. Between calls these three statements hold.

1. A slot whose count lies in `[head, tail)` holds an element and belongs to the consumer.
2. Every other slot is empty and belongs to the producer.
3. The queue is empty when `head` equals `tail` and full when `tail - head` equals the capacity.

Only the producer writes `tail`, and only the consumer writes `head`. Each side also keeps a plain, non atomic copy of the other side's index from the last time it read it: `cached_head` for the producer and `cached_tail` for the consumer.

## Every atomic operation

| | Operation | Thread and place | Order | Purpose |
| --- | --- | --- | --- | --- |
| 1 | `tail.load` | producer, start of `try_emplace` | relaxed | reads its own index |
| 2 | `head.load` | producer, only when `cached_head` says the queue is full | acquire | takes over released slots, pairs with 6 |
| 3 | `tail.store` | producer, after the element is constructed | release | publishes the element, pairs with 5 |
| 4 | `head.load` | consumer, start of `try_pop` | relaxed | reads its own index |
| 5 | `tail.load` | consumer, only when `cached_tail` says the queue is empty | acquire | takes over published elements, pairs with 3 |
| 6 | `head.store` | consumer, after the element is moved out and destroyed | release | releases the slot, pairs with 2 |
| 7 | `tail.load`, `head.load` | destructor | relaxed | finds the elements left in the ring |

The queue uses no atomic read modify write operation, no compare and swap and no fence. Neither call contains a loop, so apart from the constructor, move and destructor of the element itself, each one finishes in a bounded number of its own steps whatever the other thread is doing.

## The two happens before edges

An acquire load that reads the value a release store wrote synchronizes with that store. Everything that happened before the store in the writing thread then happens before everything that follows the load in the reading thread [1, 2]. The queue needs this in both directions.

**From producer to consumer, 3 to 5.** The producer constructs the element and then stores `tail + 1` with release. When the consumer's acquire load returns that value, the construction happens before the consumer reads the slot. With a relaxed order on either side there is no such edge. The consumer could see the new index and still read the old bytes of the slot, which is a data race and undefined behavior.

**From consumer to producer, 6 to 2.** The consumer moves the element out, destroys it and then stores `head + 1` with release. When the producer's acquire load returns that value, the move and the destruction happen before the producer constructs a new element in the same slot. With a relaxed order on either side the producer could overwrite a slot the consumer is still reading. This edge matters only once a slot is used again, so a test that sends no more elements than the capacity cannot exercise it.

## Why the cached copies are safe

A call whose cached copy already shows room or an element does not touch the other side's index. If the consumer once read `tail` as 40, it takes elements up to count 39 without another acquire load. The one load is enough for all of them, because the producer constructed all 40 elements before it stored the value 40, and so every one of those constructions happens before the load that returned it. The same argument covers the producer and the slots released before the `head` value it last read.

A cached copy can only be too small, since both indices only grow. A small `cached_tail` makes the queue look emptier than it is, and a small `cached_head` makes it look fuller. Either way the side reads the real index before it gives up. A stale copy costs one extra load and never opens a slot too early.

## Why the relaxed loads are safe

Operations 1 and 4 read an index that no other thread writes. The coherence rules of the standard apply to every atomic object at every memory order: a read that follows a write in the same thread returns that write or a later one [1, 2]. No other thread writes the index, so there is no later one, and the thread gets back the value it stored itself. The load is atomic only because the other thread reads the same object.

Before its first store a side reads the zero that the constructor wrote. The slot pointer and the mask are plain members that the constructor writes as well. Construction must therefore happen before the first call of either thread, for example because the threads start afterward.

Operation 7 runs when both threads are done. The caller must make their work happen before the destructor, for example through `std::thread::join`. That edge orders both indices and every slot, so the loads need none of their own.

If the producer role moves from one thread to another, the old producer's last call must happen before the new producer's first one through some other synchronization. The queue does not provide it. The same holds for the consumer.

## Why there is no fence

A standalone `std::atomic_thread_fence` could give the same edges, but ThreadSanitizer does not support it and can report false positives, as the GCC manual says [3]. With the order on the stores and loads themselves, the tool can check the queue as it is written.

## Cache lines

The producer's index and its cached copy share one 64 byte line, the consumer's pair has another, and the slot pointer and mask that both sides read have a third. The slot array starts on a line boundary and fills whole lines. A write by one side therefore never takes away a line that holds only the other side's data. Slots smaller than a line do share lines with their neighbors, so the two threads can still contend for a line when the queue is nearly empty or nearly full. The layout affects speed only. No speed has been measured yet.

## What the tests show

`tests/spsc_stress.cpp` sends 10 million sequence numbers between two threads through a ring of 1,024 slots, and one million through a ring of 2. It checks that each arrives once, in order, with a payload that matches its number, and compares a checksum of both ends.

On x86-64 that test says little about the memory orders. Compilers commonly translate relaxed and acquire loads to the same `MOV` instruction there, and relaxed and release stores as well [4], so a queue with the wrong orders can pass. The ThreadSanitizer job covers this. It tracks the happens before edges of the C++ model and can report a slot access that has none even when the processor happened to run it in a harmless order.

The same job also builds the stress test four more times, each time against a copy of the queue in which one of operations 2, 3, 5 and 6 is relaxed. Each of these tests passes only when ThreadSanitizer reports a data race. All four orders are therefore needed, and the job would notice if one were lost.

These are tests and not a proof. ThreadSanitizer judges the accesses of the runs it saw. Lê, Guatto, Cohen and Pop prove a bounded single producer single consumer queue correct under the C11 memory model [5]. Their proof covers their implementation and not this one.

## Sources

Read on December 23, 2026, except the paper, of which only the abstract was read.

1. cppreference, `std::memory_order`, sections Release Acquire ordering, Relaxed ordering and Modification order, https://en.cppreference.com/w/cpp/atomic/memory_order
2. C++ working draft, Data races, [intro.races], https://eel.is/c++draft/intro.races
3. GCC manual, Warning Options, `-Wno-tsan`, https://gcc.gnu.org/onlinedocs/gcc/Warning-Options.html
4. C/C++11 mappings to processors, University of Cambridge, https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html
5. N. M. Lê, A. Guatto, A. Cohen and A. Pop, Correct and Efficient Bounded FIFO Queues, SBAC-PAD 2013, https://doi.org/10.1109/SBAC-PAD.2013.8
