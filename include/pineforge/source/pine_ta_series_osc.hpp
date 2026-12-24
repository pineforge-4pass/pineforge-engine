#pragma once
// TradingView's oscillator and momentum ta.* calls whose length is a series:
// ta.stoch, ta.cci, ta.mfi, ta.mom, ta.change, ta.roc, ta.cmo, ta.wpr, ta.cog,
// ta.rising and ta.falling.
//
// TradingView compiles each of these eleven functions with a length that changes
// from bar to bar (observed on synthetic scripts, one call per script). The
// fixed-length classes of <pineforge/ta.hpp> size their window in the
// constructor, so they cannot take such a length. The classes below take the
// length on every call, as SeriesSma of <pineforge/source/pine_ta_length.hpp>
// does, and share its shape: a default constructor and one taking a
// WindowCacheCapacity, compute(<inputs>, length), recompute(<inputs>, length)
// and observe_owned_storage. The inputs are the ones the fixed-length class
// takes, in the same order; the length is always the last argument.
//
// The rule of every class: a call answers what the fixed-length call answers
// for the length of that call, on the inputs the site has received so far.
// A length that stays constant therefore gives the fixed-length class's
// values on every bar, bit for bit, na bars included, for a site that
// executes on every bar. The values TradingView gives after the length
// changes are not recorded for these eleven functions: the rule above is the
// definition of each function applied to the last `length` bars.
//
// The fixed-length call is the Pine call's. For ta.mfi and ta.cci that is
// the source layer's own type, PineMfi (pine_ta_length.hpp) and PineCci
// (<pineforge/source/pine_ta_cci.hpp>). Each answers one case differently
// from ta::MFI and ta::CCI, and SeriesMfi and SeriesCci answer that case as
// the two types do (their bullets below).
//
// Which inputs a class keeps, and what an na input does, follow the
// fixed-length class of the same function:
//
// * SeriesMom, SeriesChange, SeriesRoc: the source `length` bars back, na included. A bar
//   that skipped the call shows the source given last, and before the site's
//   first call it is na. The answer is na when that source or the current one
//   is na (`source - source[length]`, and
//   `(source - source[length]) / source[length] * 100` with na for a zero
//   `source[length]`). On a source with no na after its first value, called on
//   every bar, this is ta::Mom and ta::ROC bit for bit; after an na bar those
//   two classes read the length-th previous present sample instead, and the
//   positional rule here is the one of Pine's history subscript.
// * SeriesRising, SeriesFalling: the source of the call before and how many times
//   in a row it has risen (fallen), counted by ta::RisingRun as for ta::Rising
//   and ta::Falling. The answer is 1 when that count reaches the length of the
//   call, else 0, on an na source as well; the result type is the double those
//   two classes return.
// * SeriesCci: the mean is that of the last `length` non-na sources, the
//   deviation from it that of the last `length` bars, as in ta::CCI. An na
//   source, or an na among those bars, answers na. A mean deviation that is
//   zero up to rounding (inside the comparison band) repeats the value of
//   the call before, or gives 0 where that had none, as PineCci does.
// * SeriesCog: the weighted sum goes over the last `length` bars, the sum it is
//   divided by over the last `length` non-na sources, as in ta::COG; an na
//   among those bars makes the answer na.
// * SeriesCmo: rises count bars, falls count present changes. SeriesMfi
//   counts present prices. Both take changes against the previous call,
//   even if that call had no price.
// * SeriesStoch, SeriesWpr: the highest high and the lowest low of the last
//   `length` calls come from SeriesWindowExtreme, the series-length rule of
//   ta.highest and ta.lowest, where ta::Stoch and ta::WPR read ta::Highest
//   and ta::Lowest. For a constant length the two give the same extremes.
//
// The length is checked before anything is recorded, as SeriesSma checks it:
// an na or non-finite length stops the run ("... It must not be na"), a
// length below 1 stops it ("... It must be > 0."), a finite fraction
// truncates toward zero, and a configured lookback cap refuses a length
// whose `length - 1` exceeds it. The texts name the function without "ta.".
// A failed check changes nothing, so the next call starts from the same
// state.
//
// recompute() replaces the call made last: it starts from the state that
// call found, whatever its length was. A recompute() before the first
// compute() is that first compute().
//
// History is kept whole by default, or bounded by the lookback cap when the
// host sets one (enough for every length the cap admits). Storage is
// copy-on-write; the cache capacity controls residency only.
//
// The arithmetic is inline and is meant to be compiled with the flags the
// library exports (-ffp-contract=off): ta.cog's weighted sum must not be
// contracted into a fused multiply-add if it is to equal ta::COG's.
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/detail/ta_lookback.hpp>
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/series.hpp>
#include <pineforge/ta_compare_band.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace pineforge {
namespace source {

namespace series_osc_detail {

inline constexpr std::size_t kMaxHistorySlots =
    std::numeric_limits<std::size_t>::max() / sizeof(double);

[[noreturn]] inline void lookback_exceeded(std::uint64_t offset, std::int64_t maximum,
                                           bool beyond_uint64) {
    throw coded<std::runtime_error>(
        RunFailureCode::pine_runtime_limit,
        {{"limit", "max_bars_back"}, {"max", maximum}},
        run_error_bar_prefix() +
            "The script attempts to reference historical data that is too far from "
            "the current bar (" + (beyond_uint64 ? "more than " : "") +
            std::to_string(offset) + " bars back). The historical buffer's limit is " +
            std::to_string(maximum) + " bars.");
}

// The length of one call as the unsigned count it names, checked the way
// SeriesSma checks its own: the same rules, codes and texts, with this
// function's name.
inline std::uint64_t checked_length(double length, const char* function,
                                    std::int64_t maximum) {
    // Only invalid periods need the shared diagnostic. Valid series
    // periods retain their full unsigned range.
    if (is_na(length) || length < 1.0)
        simple_ta_length(length, function, "length");
    if (length >= 0x1p64) {
        constexpr auto last = std::numeric_limits<std::uint64_t>::max();
        if (maximum != 0) lookback_exceeded(last, maximum, length > 0x1p64);
        return last;
    }
    // The unsigned conversion preserves the integer part, including 2^63.
    const auto requested = static_cast<std::uint64_t>(length);
    if (maximum != 0 && requested - 1 > static_cast<std::uint64_t>(maximum))
        lookback_exceeded(requested - 1, maximum, false);
    return requested;
}

// How many values a history keeps under the lookback cap `maximum`: enough
// for the longest length the cap admits (`maximum + 1`) plus `extra` older
// values the function reads behind its window. 0 keeps every value: no cap,
// or a cap beyond addressable storage, which cannot cause an eviction.
inline std::size_t history_slots(std::int64_t maximum, std::size_t extra) {
    const auto cap = static_cast<std::uint64_t>(maximum);
    if (maximum == 0 || cap >= kMaxHistorySlots - extra) return 0;
    return static_cast<std::size_t>(cap) + 1 + extra;
}

// The values one call site has recorded, oldest first: all of them, or the
// newest `limit`. undo() takes back the value recorded last and brings back
// the one it pushed out, so a recompute() starts from what its bar found.
class History {
public:
    static constexpr std::size_t kChunk = 1024;

    History(WindowCacheCapacity cache, std::size_t limit) : values_(cache), limit_(limit) {}
    // Copy even from an rvalue: the counts still name the source's storage.
    History(const History&) = default;
    History& operator=(const History&) = default;

    std::size_t size() const noexcept { return count_; }

    // The value `back` records before the newest one; `back` < size().
    double newest(std::size_t back) const {
        const std::size_t offset = back + 1;
        return values_.read(offset <= next_ ? next_ - offset
                                            : values_.size() - (offset - next_));
    }

    void push(double value) {
        if (limit_ != 0 && count_ == limit_) {
            // Full: the oldest value leaves and is kept for undo().
            const double oldest = values_.read(next_);
            values_.write(next_, value);
            evicted_value_ = oldest;
            evicted_ = true;
            next_ = next_ + 1 == limit_ ? 0 : next_ + 1;
        } else {
            if (next_ == values_.size()) grow(count_ + 1);
            values_.write(next_, value);
            evicted_ = false;
            ++count_;
            ++next_;
            if (count_ == limit_) next_ = 0;
        }
        pushed_ = true;
    }

    // The call recorded nothing: there is nothing for undo() to take back.
    void skip() noexcept { pushed_ = false; }

    void undo() {
        if (!pushed_) return;
        if (evicted_) {
            const std::size_t slot = next_ == 0 ? limit_ - 1 : next_ - 1;
            values_.write(slot, evicted_value_);
            next_ = slot;
        } else {
            next_ = (next_ == 0 ? values_.size() : next_) - 1;
            --count_;
        }
        pushed_ = false;
    }

    void observe_owned_storage(OwnedStorage& out) const noexcept {
        values_.observe_owned_storage(out);
    }

private:
    // Storage grows only before it has ever been full, so the values still
    // sit in slots [0, count_) and keep their indices in the copy.
    void grow(std::size_t minimum) {
        if (minimum > kMaxHistorySlots) {
            throw coded<std::length_error>(
                RunFailureCode::scratch_capacity_exceeded, {{"resource", "layout"}},
                "history byte extent is not representable");
        }
        const std::size_t current = values_.size();
        std::size_t wanted = kChunk;
        if (current != 0)
            wanted = current > kMaxHistorySlots / 2 ? kMaxHistorySlots : 2 * current;
        wanted = std::max(wanted, minimum);
        wanted = std::min(wanted, limit_ != 0 ? limit_ : kMaxHistorySlots);
        ::pineforge::detail::WindowValues<double> next(wanted, na<double>(),
                                                       values_.cache_capacity());
        for (std::size_t i = 0; i < count_; ++i) next.write(i, values_.read(i));
        values_ = std::move(next);
    }

    ::pineforge::detail::WindowValues<double> values_;
    std::size_t limit_;        // 0: every value is kept
    std::size_t next_ = 0;     // slot of the next write
    std::size_t count_ = 0;    // values held
    bool pushed_ = false;      // the last call recorded a value
    bool evicted_ = false;     // ... and that value pushed the oldest one out
    double evicted_value_ = na<double>();
};

// The sum of the last `count` numbers the site was given, oldest first.
inline double sum_of_numbers(const SourceHistory& history, std::size_t count) {
    double sum = 0.0;
    for (std::size_t back = history.holding(count); back > 0; --back) {
        const double number = history.value(back - 1);
        if (!is_na(number)) sum += number;
    }
    return sum;
}

}  // namespace series_osc_detail

// ta.stoch(source, high, low, length) with a series length:
// 100 * (source - lowest(low, length)) / (highest(high, length) - lowest(low, length)),
// multiplying first. A missing source holds the previous bar's result as in
// ta::Stoch. Each window still samples its own bound.
class SeriesStoch {
public:
    SeriesStoch() : SeriesStoch(WindowCacheScope::current()) {}
    explicit SeriesStoch(WindowCacheCapacity cache) : highest_(cache), lowest_(cache) {}
    double compute(double source, double high, double low, double length) {
        return update(source, high, low, length, true);
    }
    double recompute(double source, double high, double low, double length) {
        return update(source, high, low, length, false);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        highest_.observe_owned_storage(out);
        lowest_.observe_owned_storage(out);
    }

private:
    double update(double source, double high, double low, double length, bool advance) {
        // Checked once here, so neither window moves on a refused length.
        (void)series_osc_detail::checked_length(length, "stoch", max_lookback_);
        const double hi = highest_.update_series(high, length, advance, true, "stoch").value;
        const double lo = lowest_.update_series(low, length, advance, false, "stoch").value;
        result_.begin_bar(advance);
        // A missing source keeps the previous result even as the bounds update.
        return result_.finish(is_na(source), source, hi, lo);
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SeriesWindowExtreme highest_;
    SeriesWindowExtreme lowest_;
    ta::StochResultHistory result_;
};

// ta.wpr(length) with a series length:
// (highest(high, length) - close) / (highest(high, length) - lowest(low, length)) * -100,
// na when either extreme is na or the two are equal, as ta::WPR answers. The
// inputs are the three ta::WPR takes, in its order: close, high, low.
class SeriesWpr {
public:
    SeriesWpr() : SeriesWpr(WindowCacheScope::current()) {}
    explicit SeriesWpr(WindowCacheCapacity cache) : highest_(cache), lowest_(cache) {}
    double compute(double close, double high, double low, double length) {
        return update(close, high, low, length, true);
    }
    double recompute(double close, double high, double low, double length) {
        return update(close, high, low, length, false);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        highest_.observe_owned_storage(out);
        lowest_.observe_owned_storage(out);
    }

private:
    double update(double close, double high, double low, double length, bool advance) {
        (void)series_osc_detail::checked_length(length, "wpr", max_lookback_);
        const double hh = highest_.update_series(high, length, advance, true, "wpr").value;
        const double ll = lowest_.update_series(low, length, advance, false, "wpr").value;
        if (is_na(hh) || is_na(ll) || hh == ll) return na<double>();
        return (hh - close) / (hh - ll) * -100.0;
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SeriesWindowExtreme highest_;
    SeriesWindowExtreme lowest_;
};

// ta.cci(source, length) with a series length:
// (source - mean) / (0.015 * mean absolute deviation), the mean over the last
// `length` non-na sources and the deviation over the last `length` bars, in
// ta::CCI's operation order (both sums oldest first). A deviation that is zero
// up to rounding, at most 1e-10 from zero, the comparison band of
// <pineforge/ta_compare_band.hpp>, repeats the value of the call before, or
// gives 0 where that had none. That is the rule of PineCci
// (<pineforge/source/pine_ta_cci.hpp>), the Pine call's fixed-length type:
// identical values such as three of 0.1 leave a deviation of one rounding
// step, on which the quotient would read about -66.67. The deviation tested
// here is the one PineCci tests: the same windows, summed in the same order.
class SeriesCci {
public:
    SeriesCci() : SeriesCci(WindowCacheScope::current()) {}
    explicit SeriesCci(WindowCacheCapacity cache) : history_(cache, max_lookback_) {}
    double compute(double source, double length) {
        const double before = value_;
        value_ = update(source, length, true, before);
        value_before_ = before;
        return value_;
    }
    double recompute(double source, double length) {
        return value_ = update(source, length, false, value_before_);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }

private:
    double update(double source, double length, bool advance, double before) {
        const std::uint64_t n = series_osc_detail::checked_length(length, "cci", max_lookback_);
        history_.give(source, advance);
        if (is_na(source) || history_.numbers() < n) return na<double>();
        const auto count = static_cast<std::size_t>(n);
        const double mean =
            series_osc_detail::sum_of_numbers(history_, count) / static_cast<double>(n);
        // Every bar with the sample it shows. The first of `count` numbers is
        // at least `count - 1` bars old.
        double md_sum = 0.0;
        std::size_t shown = history_.holding(count) - 1;
        for (std::size_t back = count; back > 0; --back) {
            while (shown > 0 && history_.age(shown - 1) >= static_cast<std::int64_t>(back - 1))
                --shown;
            md_sum += std::abs(history_.value(shown) - mean);
        }
        const double mean_dev = md_sum / static_cast<double>(n);
        if (float_band_eq(mean_dev, 0.0)) return is_na(before) ? 0.0 : before;
        return (source - mean) / (0.015 * mean_dev);
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SourceHistory history_;
    double value_ = na<double>();
    double value_before_ = na<double>();  // of the call before the last
};

// Classify each flow before dropping missing prices from the window.
// The first price and the first price after a gap count on both sides.
class SeriesMfi {
public:
    SeriesMfi() : SeriesMfi(WindowCacheScope::current()) {}
    explicit SeriesMfi(WindowCacheCapacity cache)
        : upper_(cache, series_osc_detail::history_slots(max_lookback_, 0)),
          lower_(cache, series_osc_detail::history_slots(max_lookback_, 0)) {}
    double compute(double source, double volume, double length) {
        return update(source, volume, length, false);
    }
    double recompute(double source, double volume, double length) {
        return update(source, volume, length, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        upper_.observe_owned_storage(out);
        lower_.observe_owned_storage(out);
    }

private:
    double update(double source, double volume, double length, bool replace) {
        const std::uint64_t n = series_osc_detail::checked_length(length, "mfi", max_lookback_);
        if (replace && calls_ != 0) {
            upper_.undo();
            lower_.undo();
        } else {
            saved_prev_ = prev_;
            if (calls_ < std::numeric_limits<std::uint64_t>::max()) ++calls_;
        }
        if (is_na(source)) {
            prev_ = na<double>();
            upper_.skip();
            lower_.skip();
        } else {
            prev_ = source;
            const double flow = source * volume;
            upper_.push(float_band_le(source, saved_prev_) ? 0.0 : flow);
            lower_.push(float_band_ge(source, saved_prev_) ? 0.0 : flow);
        }
        if (upper_.size() < n) return na<double>();
        double upper = 0, lower = 0;
        for (auto back = static_cast<std::size_t>(n); back > 0; --back) {
            upper += upper_.newest(back - 1);
            lower += lower_.newest(back - 1);
        }
        // PineMfi propagates a missing volume on its first complete window.
        if (calls_ == n && (std::isnan(upper) || std::isnan(lower))) return na<double>();
        if (lower == 0) return 100.0;
        // An infinite sum is a missing one, as in PineMfi.
        if (is_na(upper) || is_na(lower)) return na<double>();
        return 100.0 - 100.0 / (1.0 + upper / lower);
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    series_osc_detail::History upper_, lower_;
    double prev_ = na<double>(), saved_prev_ = na<double>();
    std::uint64_t calls_ = 0;
};

// ta.mom(source, length) with a series length: `source - source[length]`, the
// source as it was that many bars back.
class SeriesMom {
public:
    SeriesMom() : SeriesMom(WindowCacheScope::current()) {}
    explicit SeriesMom(WindowCacheCapacity cache) : history_(cache, max_lookback_, true) {}
    double compute(double source, double length) { return update(source, length, true); }
    double recompute(double source, double length) { return update(source, length, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }

private:
    double update(double source, double length, bool advance) {
        const std::uint64_t n = series_osc_detail::checked_length(length, "mom", max_lookback_);
        history_.give(source, advance);
        const double previous = history_.shown(n);
        if (is_na(source) || is_na(previous)) return na<double>();
        return source - previous;
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SourceHistory history_;
};

// ta.change(source, length) with a series length: `source - source[length]`,
// the source as it was that many bars back. The length is ta::Change's: a
// whole number that counts from zero. A length of zero reads the bar itself,
// a missing one or one below zero answers na, and neither stops the run. The
// source is recorded in every case.
class SeriesChange {
public:
    SeriesChange() : SeriesChange(WindowCacheScope::current()) {}
    explicit SeriesChange(WindowCacheCapacity cache) : history_(cache, max_lookback_, true) {}
    double compute(double source, int length) { return update(source, length, true); }
    double recompute(double source, int length) { return update(source, length, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }

private:
    double update(double source, int length, bool advance) {
        const bool counts = !is_na(length) && length >= 0;
        const std::uint64_t n = counts && length > 0
            ? series_osc_detail::checked_length(length, "change", max_lookback_) : 0;
        history_.give(source, advance);
        if (!counts) return na<double>();
        const double previous = n == 0 ? source : history_.shown(n);
        if (is_na(source) || is_na(previous)) return na<double>();
        return source - previous;
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SourceHistory history_;
};

// ta.roc(source, length) with a series length:
// `(source - source[length]) / source[length] * 100` in ta::ROC's operation
// order, na for a zero `source[length]`, which is SeriesMom's.
class SeriesRoc {
public:
    SeriesRoc() : SeriesRoc(WindowCacheScope::current()) {}
    explicit SeriesRoc(WindowCacheCapacity cache) : history_(cache, max_lookback_, true) {}
    double compute(double source, double length) { return update(source, length, true); }
    double recompute(double source, double length) { return update(source, length, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }

private:
    double update(double source, double length, bool advance) {
        const std::uint64_t n = series_osc_detail::checked_length(length, "roc", max_lookback_);
        history_.give(source, advance);
        const double previous = history_.shown(n);
        if (is_na(source) || is_na(previous) || previous == 0.0) return na<double>();
        return (source - previous) / previous * 100.0;
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SourceHistory history_;
};

// ta.cmo(series, length) needs two histories: the last `length` bars
// for rises, and the last `length` present changes for falls.
class SeriesCmo {
public:
    SeriesCmo() : SeriesCmo(WindowCacheScope::current()) {}
    explicit SeriesCmo(WindowCacheCapacity cache)
        : rises_(cache, series_osc_detail::history_slots(max_lookback_, 0)),
          falls_(cache, series_osc_detail::history_slots(max_lookback_, 0)) {}
    double compute(double source, double length) { return update(source, length, false); }
    double recompute(double source, double length) { return update(source, length, true); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        rises_.observe_owned_storage(out);
        falls_.observe_owned_storage(out);
    }

private:
    double update(double source, double length, bool replace) {
        const std::uint64_t n = series_osc_detail::checked_length(length, "cmo", max_lookback_);
        if (replace) {
            rises_.undo();
            falls_.undo();
        } else {
            saved_prev_ = prev_;
        }
        prev_ = source;
        if (is_na(source) || is_na(saved_prev_)) {
            rises_.push(0.0);
            falls_.skip();
        } else {
            const double diff = source - saved_prev_;
            rises_.push(diff > 0 ? diff : 0.0);
            falls_.push(diff > 0 ? 0.0 : -diff);
        }
        if (falls_.size() < n) return na<double>();
        double up_sum = 0, down_sum = 0;
        for (auto back = static_cast<std::size_t>(n); back > 0; --back) {
            up_sum += rises_.newest(back - 1);
            down_sum += falls_.newest(back - 1);
        }
        const double denom = up_sum + down_sum;
        if (denom == 0) return na<double>();
        return 100.0 * (up_sum - down_sum) / denom;
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    series_osc_detail::History rises_, falls_;
    double prev_ = na<double>(), saved_prev_ = na<double>();
};

// ta.cog(source, length) with a series length: minus the sum of
// source[i] * (i + 1) over the last `length` bars, newest first, over the sum
// of the last `length` non-na sources, oldest first, as ta::COG adds them; na
// on a zero sum and until `length` of them exist.
class SeriesCog {
public:
    SeriesCog() : SeriesCog(WindowCacheScope::current()) {}
    explicit SeriesCog(WindowCacheCapacity cache) : history_(cache, max_lookback_) {}
    double compute(double source, double length) { return update(source, length, true); }
    double recompute(double source, double length) { return update(source, length, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }

private:
    double update(double source, double length, bool advance) {
        const std::uint64_t n = series_osc_detail::checked_length(length, "cog", max_lookback_);
        history_.give(source, advance);
        if (history_.numbers() < n) return na<double>();
        const auto count = static_cast<std::size_t>(n);
        double num = 0;
        std::size_t shown = 0;   // the sample that the bar i bars back shows
        for (std::size_t i = 0; i < count; ++i) {
            while (history_.age(shown) < static_cast<std::int64_t>(i)) ++shown;
            num += history_.value(shown) * static_cast<double>(i + 1);
        }
        const double den = series_osc_detail::sum_of_numbers(history_, count);
        if (den == 0) return na<double>();
        return -num / den;
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SourceHistory history_;
};

// ta.rising(source, length) with a series length: 1 when the source has risen at
// least `length` times in a row (ta::RisingRun), else 0. There is no history to
// cache.
class SeriesRising {
public:
    SeriesRising() = default;
    explicit SeriesRising(WindowCacheCapacity) {}
    double compute(double source, double length) { return update(source, length, false); }
    double recompute(double source, double length) { return update(source, length, true); }
    // All retained fields are inline scalars.
    void observe_owned_storage(OwnedStorage&) const noexcept {}

private:
    double update(double source, double length, bool replace) {
        const std::uint64_t n =
            series_osc_detail::checked_length(length, "rising", max_lookback_);
        const long long moves = replace ? run_.recompute(source) : run_.compute(source);
        return static_cast<std::uint64_t>(moves) >= n;
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    ta::RisingRun run_;
};

// ta.falling(source, length) with a series length: SeriesRising's mirror.
class SeriesFalling {
public:
    SeriesFalling() = default;
    explicit SeriesFalling(WindowCacheCapacity) {}
    double compute(double source, double length) { return update(source, length, false); }
    double recompute(double source, double length) { return update(source, length, true); }
    // All retained fields are inline scalars.
    void observe_owned_storage(OwnedStorage&) const noexcept {}

private:
    double update(double source, double length, bool replace) {
        const std::uint64_t n =
            series_osc_detail::checked_length(length, "falling", max_lookback_);
        const long long moves = replace ? run_.recompute(-source) : run_.compute(-source);
        return static_cast<std::uint64_t>(moves) >= n;
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    ta::RisingRun run_;
};

}  // namespace source
}  // namespace pineforge

// Feature macros: one per class above.
#define PINEFORGE_HAS_PINE_SERIES_STOCH 1
#define PINEFORGE_HAS_PINE_SERIES_CCI 1
#define PINEFORGE_HAS_PINE_SERIES_MFI 1
#define PINEFORGE_HAS_PINE_SERIES_MOM 1
#define PINEFORGE_HAS_PINE_SERIES_CHANGE 1
#define PINEFORGE_HAS_PINE_SERIES_ROC 1
#define PINEFORGE_HAS_PINE_SERIES_CMO 1
#define PINEFORGE_HAS_PINE_SERIES_WPR 1
#define PINEFORGE_HAS_PINE_SERIES_COG 1
#define PINEFORGE_HAS_PINE_SERIES_RISING 1
#define PINEFORGE_HAS_PINE_SERIES_FALLING 1
