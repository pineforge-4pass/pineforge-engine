#pragma once
#include "na.hpp"
#include "window_sum.hpp"
#include "detail/ta_sample_storage.hpp"
#include <cstdint>
#include <deque>

namespace pineforge {

namespace math {

/// Rolling sum over the last `length` non-na sources for PineScript
/// `math.sum(source, length)` (not one of the `ta` builtins). Returns na
/// until seeded, then holds the seeded sum on na-input bars.
class Sum {
    KahanWindowSum window_;   // TradingView's sliding-window arithmetic (window_sum.hpp)
    int length_;

public:
    explicit Sum(int length);
    double compute(double src);
    double recompute(double src);
};

/// The numbers of Java's standard generator (`java.util.Random`, `nextDouble`)
/// for `math.random(min, max, seed)`. Each place in the script that draws owns
/// one object. It keeps a stream for each seed that it has met: the first draw
/// with a seed begins the stream, and every later draw with that seed takes the
/// next number of it, whatever seeds came in between. A copy goes on by itself.
///
/// As in Java, the low 48 bits of a seed count. They are all 0 in na, so an na
/// seed draws the numbers of Java's seed 0.
///
/// A seed of 0 begins no stream. If the seed is fixed before the first bar, 0
/// is no seed: the place draws with a seed of its own, made from `place`, its
/// number in the script. Two places begin apart, and every run draws the same
/// numbers. If the seed is worked out on each bar, 0 goes on with the stream
/// that the place drew from last. Before its first seed a place stands at
/// state 0 of the generator.
class RandomStream {
    static constexpr uint64_t kMultiplier = 0x5DEECE66DULL;
    static constexpr uint64_t kLow48 = 0xFFFFFFFFFFFFULL;
    static constexpr uint64_t kNoSeed = ~uint64_t{0};   // a seed has 48 bits

    struct Stream {
        uint64_t seed = kNoSeed;   // the 48 bits that count, once it has begun
        uint64_t state = 0;        // 48 bits

        bool begun() const { return seed != kNoSeed; }
        void begin(uint64_t with) {
            seed = with;
            state = with ^ kMultiplier;
        }
        // One step of the generator: the top `bits` bits of the new state.
        uint64_t step(int bits) {
            state = (state * kMultiplier + 11) & kLow48;
            return state >> (48 - bits);
        }
        // The next number, at least 0 and below 1.
        double next() {
            const uint64_t high = step(26);
            const uint64_t low = step(27);
            return static_cast<double>((high << 27) + low) / 9007199254740992.0;
        }
        void observe_owned_storage(OwnedStorage&) const noexcept {}   // scalar record
    };

    Stream first_;                      // most places meet one seed only
    detail::TaSlots<Stream> others_;    // the other seeds: a hash table of 2^n slots
    std::size_t taken_ = 0;             // the slots in use, at most three quarters
    uint64_t last_ = kNoSeed;           // the seed of the stream drawn from last

    // The slot of a seed, or the free one where it belongs.
    std::size_t slot(uint64_t seed) const {
        const std::size_t mask = others_.size() - 1;
        std::size_t at = ((seed * 0x9E3779B97F4A7C15ULL) >> 32) & mask;
        for (Stream met = others_[at]; met.begun() && met.seed != seed; met = others_[at])
            at = (at + 1) & mask;
        return at;
    }

    void widen() {
        const detail::TaSlots<Stream> before = std::move(others_);
        others_.reset(2 * before.size());
        for (std::size_t i = 0; i < before.size(); ++i) {
            const Stream met = before[i];
            if (met.begun()) others_.write(slot(met.seed), met);
        }
    }

    // The next number of the stream for a seed. The first one begins it. Until
    // a seed comes, `first_` goes on from state 0.
    double next(uint64_t seed) {
        last_ = seed;
        if (!first_.begun() && seed != kNoSeed) first_.begin(seed);
        if (first_.seed == seed) return first_.next();
        if (others_.empty()) others_.reset(8);
        const std::size_t at = slot(seed);
        Stream stream = others_[at];
        if (!stream.begun()) {
            stream.begin(seed);
            ++taken_;
        }
        const double drawn = stream.next();
        others_.write(at, stream);
        if (4 * taken_ > 3 * others_.size()) widen();
        return drawn;
    }

    static int64_t own_seed(uint32_t place) {
        return static_cast<int64_t>((uint64_t{place} + 1) * 0x9E3779B97F4A7C15ULL);
    }

public:
    /// The next number for a seed that is worked out on each bar, stretched over
    /// a range: 0 gives `min`, 1 would give `max`, which may lie below `min`. An
    /// na end gives na, and the number is taken all the same.
    double draw(double min, double max, int64_t seed) {
        const uint64_t stream = seed ? static_cast<uint64_t>(seed) & kLow48 : last_;
        return min + next(stream) * (max - min);
    }

    /// The same for a seed that is fixed before the first bar, 0 if there is none.
    double draw(double min, double max, int64_t seed, uint32_t place) {
        return draw(min, max, seed ? seed : own_seed(place));
    }

    void observe_owned_storage(OwnedStorage& out) const noexcept {
        observe_owned_members(out, others_);
    }
};

} // namespace math

} // namespace pineforge
