// A bounded lock free queue for one producer thread and one consumer thread.
// It is a ring with a power of two capacity. Each side owns one index, keeps a
// cached copy of the other side's index, and reads the real one only when the
// cached copy says the ring is full or empty. docs/memory-ordering.md gives the
// order of every atomic operation and the reason for it.
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace rob {

// The line size of x86-64. std::hardware_destructive_interference_size is not used
// because GCC warns that its value can change with the tuning flags.
inline constexpr std::size_t kCacheLine = 64;

template <typename T>
class SpscQueue {
    static_assert(std::is_object_v<T> && !std::is_const_v<T> && !std::is_volatile_v<T>);
    static_assert(std::is_nothrow_destructible_v<T>, "a slot is destroyed between two index updates");
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

public:
    // Every slot is usable, so a queue of capacity 8 holds 8 elements. Construction must
    // happen before the first call of either thread.
    explicit SpscQueue(std::size_t capacity) {
        if (!std::has_single_bit(capacity))
            throw std::invalid_argument("SpscQueue capacity must be a power of two");
        if (capacity > (std::numeric_limits<std::size_t>::max() - kCacheLine) / sizeof(T))
            throw std::length_error("SpscQueue capacity is too large");
        // The array starts on a line and fills whole lines, so no other allocation
        // shares a line with a slot.
        const std::size_t bytes = (capacity * sizeof(T) + kCacheLine - 1) / kCacheLine * kCacheLine;
        shared_.slots = static_cast<T*>(::operator new(bytes, kSlotAlign));
        shared_.mask = capacity - 1;
    }

    // Both threads must be done with the queue, and their work must happen before this
    // call, for example through a join.
    ~SpscQueue() {
        const std::uint64_t tail = producer_.tail.load(std::memory_order_relaxed);
        for (std::uint64_t i = consumer_.head.load(std::memory_order_relaxed); i != tail; ++i)
            std::destroy_at(slot(i));
        ::operator delete(shared_.slots, kSlotAlign);
    }

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    std::size_t capacity() const { return shared_.mask + 1; }

    // Producer thread only. Returns false when the queue is full, and then the
    // arguments have not been touched. If the constructor of T throws, the queue is
    // unchanged.
    template <typename... Args>
    bool try_emplace(Args&&... args) {
        const std::uint64_t tail = producer_.tail.load(std::memory_order_relaxed);
        if (tail - producer_.cached_head == capacity()) {
            producer_.cached_head = consumer_.head.load(std::memory_order_acquire);
            if (tail - producer_.cached_head == capacity()) return false;
        }
        std::construct_at(slot(tail), std::forward<Args>(args)...);
        producer_.tail.store(tail + 1, std::memory_order_release);
        return true;
    }

    bool try_push(const T& value) { return try_emplace(value); }
    bool try_push(T&& value) { return try_emplace(std::move(value)); }

    // Consumer thread only. Moves the oldest element into `out`. Returns false when the
    // queue is empty, and then `out` has not been touched. If the move assignment of T
    // throws, the element stays at the front in whatever state the assignment left it.
    bool try_pop(T& out) {
        const std::uint64_t head = consumer_.head.load(std::memory_order_relaxed);
        if (head == consumer_.cached_tail) {
            consumer_.cached_tail = producer_.tail.load(std::memory_order_acquire);
            if (head == consumer_.cached_tail) return false;
        }
        T* const s = slot(head);
        out = std::move(*s);
        std::destroy_at(s);
        consumer_.head.store(head + 1, std::memory_order_release);
        return true;
    }

private:
    static constexpr std::align_val_t kSlotAlign{alignof(T) > kCacheLine ? alignof(T) : kCacheLine};

    // The indices count elements since the start and never wrap to zero in practice:
    // 64 bits last more than 500 years at a billion elements a second. The slot is the
    // index modulo the capacity.
    T* slot(std::uint64_t index) const {
        return shared_.slots + static_cast<std::size_t>(index & shared_.mask);
    }

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)  // the padding from alignas is the point
#endif
    // Written once by the constructor and then only read, by both sides.
    struct alignas(kCacheLine) Shared {
        T* slots = nullptr;
        std::size_t mask = 0;
    };
    // Only the producer writes this line.
    struct alignas(kCacheLine) Producer {
        std::atomic<std::uint64_t> tail{0};
        std::uint64_t cached_head = 0;
    };
    // Only the consumer writes this line.
    struct alignas(kCacheLine) Consumer {
        std::atomic<std::uint64_t> head{0};
        std::uint64_t cached_tail = 0;
    };
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    static_assert(sizeof(Shared) == kCacheLine && sizeof(Producer) == kCacheLine &&
                  sizeof(Consumer) == kCacheLine);

    Shared shared_;
    Producer producer_;
    Consumer consumer_;
};

}  // namespace rob
