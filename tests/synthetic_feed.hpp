// A framed ITCH 5.0 byte stream made from a fixed seed, for the tests that need a
// file or a buffer in the shape scripts/fetch_itch.py writes. The bytes are placed by
// the offsets of the Nasdaq specification. No Nasdaq data is used.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace synthetic {

inline constexpr std::uint16_t kLocate = 7;

class Feed {
public:
    explicit Feed(std::uint64_t seed) : state_(seed) {}

    // Adds, executions, cancels, deletes and replaces of live orders in one instrument,
    // with adds for a second instrument and system events in between.
    std::vector<std::uint8_t> make(std::size_t messages) {
        for (std::size_t i = 0; i < messages; ++i) {
            now_ns_ += below(2000);
            const std::uint32_t dice = below(100);
            if (dice < 2) {
                begin('S', 12, 0);
                put(11, 'Q', 1);
            } else if (dice < 6) {
                add(next_ref_++, 1 + below(500), kLocate + 1);
            } else if (live_.size() < 50 || (dice < 45 && live_.size() < 2000)) {
                const std::uint32_t shares = 1 + below(500);
                live_.push_back({next_ref_, shares});
                add(next_ref_++, shares, kLocate);
            } else {
                change(dice, below(static_cast<std::uint32_t>(live_.size())));
            }
        }
        return std::move(out_);
    }

private:
    struct Live {
        std::uint64_t ref;
        std::uint32_t shares;
    };

    std::uint32_t below(std::uint32_t n) {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return static_cast<std::uint32_t>((state_ * 2685821657736338717ULL) >> 33) % n;
    }

    void begin(char type, std::size_t length, std::uint16_t locate) {
        out_.push_back(static_cast<std::uint8_t>(length >> 8));
        out_.push_back(static_cast<std::uint8_t>(length));
        start_ = out_.size();
        out_.resize(start_ + length);
        out_[start_] = static_cast<std::uint8_t>(type);
        put(1, locate, 2);
        put(5, now_ns_, 6);
    }

    void put(std::size_t offset, std::uint64_t value, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            out_[start_ + offset + i] = static_cast<std::uint8_t>(value >> (8 * (n - 1 - i)));
    }

    std::uint32_t price() { return 1000000 + below(300) * 100; }

    void add(std::uint64_t ref, std::uint32_t shares, std::uint16_t locate) {
        begin('A', 36, locate);
        put(11, ref, 8);
        put(19, below(2) != 0 ? 'B' : 'S', 1);
        put(20, shares, 4);
        for (std::size_t i = 0; i < 8; ++i) put(24 + i, ' ', 1);
        put(32, price(), 4);
    }

    void change(std::uint32_t dice, std::size_t at) {
        Live& o = live_[at];
        if (dice < 60) {
            const std::uint32_t n = 1 + below(o.shares);
            begin('E', 31, kLocate);
            put(11, o.ref, 8);
            put(19, n, 4);
            take(at, n);
        } else if (dice < 65) {
            const std::uint32_t n = 1 + below(o.shares);
            begin('X', 23, kLocate);
            put(11, o.ref, 8);
            put(19, n, 4);
            take(at, n);
        } else if (dice < 85) {
            begin('D', 19, kLocate);
            put(11, o.ref, 8);
            take(at, o.shares);
        } else {
            const std::uint64_t old = std::exchange(o.ref, next_ref_++);
            o.shares = 1 + below(500);
            begin('U', 35, kLocate);
            put(11, old, 8);
            put(19, o.ref, 8);
            put(27, o.shares, 4);
            put(31, price(), 4);
        }
    }

    void take(std::size_t at, std::uint32_t shares) {
        live_[at].shares -= shares;
        if (live_[at].shares != 0) return;
        live_[at] = live_.back();
        live_.pop_back();
    }

    std::uint64_t state_;
    std::uint64_t now_ns_ = 34200000000000ULL;  // 09:30:00
    std::uint64_t next_ref_ = 1;
    std::size_t start_ = 0;
    std::vector<Live> live_;
    std::vector<std::uint8_t> out_;
};

}  // namespace synthetic
