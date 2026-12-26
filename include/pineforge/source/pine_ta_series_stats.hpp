#pragma once
// Statistics built-ins whose length is a per-call (series) value: ta.stdev,
// ta.variance, ta.dev, ta.range, ta.median, ta.mode, ta.percentrank,
// ta.percentile_linear_interpolation, ta.correlation and math.sum.
//
// TradingView compiles a series length for each of them (observed in
// November 2026 on synthetic scripts whose length changes on every bar).
// The replay rules below specify finite results. A running math.sum that
// overflows stays na even when the length changes.
//
// Every class takes the length on each call, as SeriesSma does, and answers
// what the fixed-length class of <pineforge/ta.hpp> answers for that length
// (for math.sum, math::Sum's window):
//
// * While the length of a call site stays the same, every call goes to one
//   fixed-length object (ta.range, ta.percentrank and ta.correlation: see
//   below), so the values are that class's own, bit for bit, its na rule
//   included. A site whose length never changes is the fixed-length call.
// * A call with another length builds the fixed-length object of the new
//   length and replays the site's retained inputs through it, oldest first,
//   then the current input. The answer is the function over the last
//   `length` inputs as a new fixed-length object computes it.
// * ta.stdev, ta.variance, ta.median, ta.mode and math.sum never let an na
//   source into their window, so the site retains its non-na sources and the
//   window is the last `length` of them. An na call holds the value of the
//   full window, as the fixed-length classes do.
// * ta.dev takes its mean over the last `length` non-na sources and the
//   distances from it over the last `length` bars, so the site retains each
//   source with its bar (SourceHistory, pine_ta_length.hpp). An na among those
//   bars makes the answer na.
// * ta.percentrank ranks the current source among the `length` bars before it,
//   na included. The site retains each source with its bar as well: a bar that
//   skipped the call shows the source given last, and one before the site's
//   first call shows none. The answer is na on the chart's first `length` bars.
// * ta.percentile_linear_interpolation keeps one slot per call, na included:
//   the window is the last `length` calls. After a length change it is
//   replayed in call order, as SeriesPercentileNearestRank replays its own.
// * ta.correlation takes the last `length` present values of each source
//   and of their product separately. A length change reads each history
//   directly, as their oldest values can come from three different calls.
// * ta.range is the high minus the low of the last `length` present sources.
//   It answers na until it has that many, including when the length grows.
//   A missing source adds no value to either window.
// * A call whose window needs more inputs than the site holds answers na.
//   No allocation is proportional to a length beyond the retained inputs.
//
// The length is checked before anything is updated, by SeriesSma's rule and
// with SeriesSma's errors: an na or infinite length, a length below one
// after truncation toward zero, or a length beyond a configured lookback cap
// stops the run. Lookback is unlimited unless the host sets a cap; with a
// cap a site retains its last cap + 2 inputs (math.sum uses SeriesSma's
// cap + 1 ring and a separate saved eviction).
//
// recompute() runs the current call again with other inputs, or another
// length, from the state the call found. Each compute() is one logical
// update of its site.
//
// math.sum and ta.stdev replay their finite sums on a length
// change. SeriesSma adjusts one running pair instead, so the two can differ
// in the last bits of a sum.
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/detail/ta_lookback.hpp>
#include <pineforge/na.hpp>
#include <pineforge/owned_storage.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/series.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/ta_compare_band.hpp>
#include <pineforge/window_sum.hpp>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace pineforge {
namespace source {

namespace series_stats_detail {

// simple_ta_length stops the run for an na, zero or negative value with
// TradingView's text; the callers pass only such a value.
[[noreturn]] inline void stop_for_length(double value, const char* function) {
    simple_ta_length(value, function, "length");
    pine_engine_invariant("a per-call length that must stop the run passed its check");
}

[[noreturn]] inline void stop_for_lookback(std::uint64_t offset, std::int64_t maximum,
                                           bool beyond_uint64) {
    const std::string text = run_error_bar_prefix() +
        "The script attempts to reference historical data that is too far from "
        "the current bar (" + (beyond_uint64 ? "more than " : "") + std::to_string(offset) +
        " bars back). The historical buffer's limit is " + std::to_string(maximum) + " bars.";
    pine_limit_stop("max_bars_back", maximum, text.c_str());
}

// SeriesSma's check of a per-call length, reported for `function`: the
// length truncated toward zero, or a stopped run.
inline std::uint64_t checked_length(double length, const char* function,
                                    std::int64_t maximum) {
    if (!std::isfinite(length)) stop_for_length(na<double>(), function);
    if (!(length >= 1.0)) stop_for_length(length, function);
    if (length >= 0x1p64) {
        constexpr auto last = std::numeric_limits<std::uint64_t>::max();
        if (maximum != 0) stop_for_lookback(last, maximum, length > 0x1p64);
        return last;
    }
    const auto requested = static_cast<std::uint64_t>(length);
    if (maximum != 0 && requested - 1 > static_cast<std::uint64_t>(maximum))
        stop_for_lookback(requested - 1, maximum, false);
    return requested;
}

// The length a fixed-length class is built with. A window longer than the
// inputs a site holds is never built, so the limit is not reached.
inline int fixed_length(std::uint64_t length) {
    return length > static_cast<std::uint64_t>(INT_MAX) ? INT_MAX : static_cast<int>(length);
}

// How many inputs a site retains: all of them (0) without a lookback cap,
// else the current one and the cap + 1 before it. A cap beyond addressable
// storage cannot cause eviction.
inline std::size_t retained_inputs(std::int64_t maximum) {
    constexpr std::size_t slots = std::numeric_limits<std::size_t>::max() / sizeof(double);
    if (maximum <= 0 || static_cast<std::uint64_t>(maximum) >= slots - 2) return 0;
    return static_cast<std::size_t>(maximum) + 2;
}

// The inputs one call site has recorded, oldest first. Without a limit every
// input is kept; with one the oldest leaves when the limit is reached.
// Numeric storage is copy-on-write and follows the cache capacity given at
// construction.
class Inputs {
public:
    Inputs(WindowCacheCapacity cache, std::size_t keep) : values_(cache), keep_(keep) {}
    // Copy even from an rvalue: the counts still name the source's storage.
    Inputs(const Inputs&) = default;
    Inputs& operator=(const Inputs&) = default;

    std::size_t size() const { return stored_; }
    WindowCacheCapacity cache_capacity() const { return values_.cache_capacity(); }
    void append(double value) {
        if (keep_ != 0 && stored_ == keep_) {
            oldest_ = oldest_ + 1 == values_.size() ? 0 : oldest_ + 1;
            --stored_;
        }
        if (stored_ == values_.size()) grow();
        values_.write(slot(stored_), value);
        ++stored_;
    }
    // The newest input leaves; the caller keeps size() above zero.
    void pop_back() { --stored_; }
    // The newest input is replaced; the caller keeps size() above zero.
    void replace_back(double value) { values_.write(slot(stored_ - 1), value); }
    // The input `back` places before the newest (0 is the newest); the
    // caller keeps `back` below size().
    double from_back(std::size_t back) const { return values_.read(slot(stored_ - 1 - back)); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        values_.observe_owned_storage(out);
    }

private:
    using Values = ::pineforge::detail::WindowValues<double>;

    std::size_t slot(std::size_t index) const {
        const std::size_t remaining = values_.size() - oldest_;
        return index >= remaining ? index - remaining : oldest_ + index;
    }
    // Storage grows only before a limit is reached, when it has not wrapped.
    void grow() {
        constexpr std::size_t most = std::numeric_limits<std::size_t>::max() / sizeof(double);
        const std::size_t held = values_.size();
        std::size_t capacity = held == 0 ? Values::kChunk : (held > most / 2 ? most : 2 * held);
        // One more than the representable extent is refused by the storage.
        if (capacity <= held) capacity = held + 1;
        if (keep_ != 0 && capacity > keep_) capacity = keep_;
        Values next(capacity, na<double>(), values_.cache_capacity());
        for (std::size_t index = 0; index < stored_; ++index)
            next.write(index, values_.read(slot(index)));
        values_ = std::move(next);
        oldest_ = 0;
    }

    Values values_;
    std::size_t keep_;
    std::size_t oldest_ = 0;   // where the oldest retained input is stored
    std::size_t stored_ = 0;
};

// The fixed-length object of `length`: built with `option` where the class
// takes one (ta::StdDev and ta::Variance: biased).
template <class Window>
void build_window(std::optional<Window>& window, int length, bool option) {
    if constexpr (std::is_constructible_v<Window, int, bool>) {
        window.emplace(length, option);
    } else {
        static_cast<void>(option);
        window.emplace(length);
    }
}

// A site of a function whose fixed-length class `Window` skips na sources:
// the site retains its non-na sources and `Window` holds the last `length`
// of them. `option` is the function's second constructor argument (biased),
// false for a function that has none. While a Window exists, its last call
// is this site's last call. A Window built by a call holds the sources of
// that call's window only, not the one that was the oldest before the call,
// so its own rewind cannot answer for the call run again (an na source would
// find a window that is not full): that call builds the Window again.
template <class Window>
class ValidSources {
public:
    explicit ValidSources(WindowCacheCapacity cache)
        : history_(cache, retained_inputs(max_lookback_)) {}
    ValidSources(const ValidSources&) = default;
    ValidSources& operator=(const ValidSources&) = default;

    double update(const char* function, double source, double length, bool option,
                  bool replace) {
        const std::uint64_t requested = checked_length(length, function, max_lookback_);
        const bool again = replace && called_;
        if (again && pushed_) history_.pop_back();
        const bool push = !is_na(source);
        if (push) history_.append(source);
        called_ = true;
        pushed_ = push;
        if (requested > history_.size()) {
            window_.reset();
            return na<double>();
        }
        const bool carried = window_.has_value() && !(again && built_) &&
                             window_length_ == requested && window_option_ == option;
        if (carried) {
            built_ = false;
            return again ? window_->recompute(source) : window_->compute(source);
        }
        series_stats_detail::build_window(window_, fixed_length(requested), option);
        built_ = true;
        window_length_ = requested;
        window_option_ = option;
        // The window's earlier sources, oldest first, then this call.
        const std::size_t newest = push ? 1 : 0;
        for (std::size_t earlier = static_cast<std::size_t>(requested) - newest; earlier != 0;
             --earlier)
            window_->compute(history_.from_back(newest + earlier - 1));
        return window_->compute(source);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, history_, window_);
    }

private:
    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    Inputs history_;
    std::optional<Window> window_;
    std::uint64_t window_length_ = 0;
    bool window_option_ = false;
    bool called_ = false;
    bool pushed_ = false;      // the last call recorded its source
    bool built_ = false;       // the last call built window_
};

// A site of a one-source function whose fixed-length class `Window` keeps
// one slot per call, na included. `step(window, source, again)` makes one
// call of the fixed-length object. While a Window exists, its last call is
// this site's last call.
template <class Window>
class EveryCall {
public:
    explicit EveryCall(WindowCacheCapacity cache)
        : history_(cache, retained_inputs(max_lookback_)) {}
    EveryCall(const EveryCall&) = default;
    EveryCall& operator=(const EveryCall&) = default;

    template <class Step>
    double update(const char* function, double source, double length, bool replace, Step step) {
        const std::uint64_t requested = checked_length(length, function, max_lookback_);
        const bool again = replace && called_;
        if (again) history_.replace_back(source);
        else history_.append(source);
        called_ = true;
        if (requested > history_.size()) {
            window_.reset();
            return na<double>();
        }
        if (window_ && window_length_ == requested) return step(*window_, source, again);
        {
            const WindowCacheScope scope(history_.cache_capacity());
            window_.emplace(fixed_length(requested));
        }
        window_length_ = requested;
        for (std::size_t back = static_cast<std::size_t>(requested) - 1; back != 0; --back)
            step(*window_, history_.from_back(back), false);
        return step(*window_, source, false);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        ::pineforge::observe_owned_members(out, history_, window_);
    }

private:
    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    Inputs history_;
    std::optional<Window> window_;
    std::uint64_t window_length_ = 0;
    bool called_ = false;
};

}  // namespace series_stats_detail

// math.sum(source, length) with a series length.
class SeriesMathSum {
public:
    SeriesMathSum() : SeriesMathSum(WindowCacheScope::current()) {}
    explicit SeriesMathSum(WindowCacheCapacity cache) : core_(cache) {}
    SeriesMathSum(const SeriesMathSum&) = default;
    SeriesMathSum& operator=(const SeriesMathSum&) = default;
    double compute(double source, double length) {
        return update(source, length, false);
    }
    double recompute(double source, double length) {
        return update(source, length, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }

private:
    double update(double source, double length, bool replace) {
        const auto requested = series_stats_detail::checked_length(length, "sum", core_.max_lookback_);
        // As with ValidSources, replay the first full window of each length
        // and any replacement of that bar. The ring also carries partial sums.
        const bool replay = requested != full_length_ || (replace && replayed_);
        const auto mode = replay ? SeriesSma::Output::ReplaySum : SeriesSma::Output::Sum;
        const double value = core_.update(source, requested, replace, mode);
        full_length_ = core_.active_.count == requested ? requested : 0;
        replayed_ = replay;
        return value;
    }

    SeriesSma core_;
    std::uint64_t full_length_ = 0;
    bool replayed_ = false;
};

// ta.stdev(source, length, biased) with a series length. `biased` is taken
// on each call, before the length; the two-argument forms are biased = true.
class SeriesStdev {
public:
    SeriesStdev() : SeriesStdev(WindowCacheScope::current()) {}
    explicit SeriesStdev(WindowCacheCapacity cache) : core_(cache) {}
    SeriesStdev(const SeriesStdev&) = default;
    SeriesStdev& operator=(const SeriesStdev&) = default;
    double compute(double source, double length) { return compute(source, true, length); }
    double compute(double source, bool biased, double length) {
        return core_.update("stdev", source, length, biased, false);
    }
    double recompute(double source, double length) { return recompute(source, true, length); }
    double recompute(double source, bool biased, double length) {
        return core_.update("stdev", source, length, biased, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }

private:
    series_stats_detail::ValidSources<ta::StdDev> core_;
};

// ta.variance(source, length, biased) with a series length. `biased` is
// taken on each call, before the length; the two-argument forms are
// biased = true.
class SeriesVariance {
public:
    SeriesVariance() : SeriesVariance(WindowCacheScope::current()) {}
    explicit SeriesVariance(WindowCacheCapacity cache) : core_(cache) {}
    SeriesVariance(const SeriesVariance&) = default;
    SeriesVariance& operator=(const SeriesVariance&) = default;
    double compute(double source, double length) { return compute(source, true, length); }
    double compute(double source, bool biased, double length) {
        return core_.update("variance", source, length, biased, false);
    }
    double recompute(double source, double length) { return recompute(source, true, length); }
    double recompute(double source, bool biased, double length) {
        return core_.update("variance", source, length, biased, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }

private:
    series_stats_detail::ValidSources<ta::Variance> core_;
};

// ta.dev(source, length) with a series length.
class SeriesDev {
public:
    SeriesDev() : SeriesDev(WindowCacheScope::current()) {}
    explicit SeriesDev(WindowCacheCapacity cache) : core_(cache) {}
    SeriesDev(const SeriesDev&) = default;
    SeriesDev& operator=(const SeriesDev&) = default;
    double compute(double source, double length) { return update(source, length, true); }
    double recompute(double source, double length) { return update(source, length, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }

private:
    double update(double source, double length, bool advance) {
        return core_.call(
            source, series_stats_detail::checked_length(length, "dev", core_.max_lookback()),
            advance);
    }

    ReplayedWindow<ta::Dev> core_;
};

// ta.median(source, length) with a series length.
class SeriesMedian {
public:
    SeriesMedian() : SeriesMedian(WindowCacheScope::current()) {}
    explicit SeriesMedian(WindowCacheCapacity cache) : core_(cache) {}
    SeriesMedian(const SeriesMedian&) = default;
    SeriesMedian& operator=(const SeriesMedian&) = default;
    double compute(double source, double length) {
        return core_.update("median", source, length, false, false);
    }
    double recompute(double source, double length) {
        return core_.update("median", source, length, false, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }

private:
    series_stats_detail::ValidSources<ta::Median> core_;
};

// ta.mode(source, length) with a series length.
class SeriesMode {
public:
    SeriesMode() : SeriesMode(WindowCacheScope::current()) {}
    explicit SeriesMode(WindowCacheCapacity cache) : core_(cache) {}
    SeriesMode(const SeriesMode&) = default;
    SeriesMode& operator=(const SeriesMode&) = default;
    double compute(double source, double length) {
        return core_.update("mode", source, length, false, false);
    }
    double recompute(double source, double length) {
        return core_.update("mode", source, length, false, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }

private:
    series_stats_detail::ValidSources<ta::Mode> core_;
};

// ta.range(source, length) waits for a full window of present sources.
class SeriesRange {
public:
    SeriesRange() : SeriesRange(WindowCacheScope::current()) {}
    explicit SeriesRange(WindowCacheCapacity cache);
    SeriesRange(const SeriesRange&) = default;
    SeriesRange& operator=(const SeriesRange&) = default;
    double compute(double source, double length) {
        return sample(source, length, true);
    }
    double recompute(double source, double length) {
        return sample(source, length, false);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        highest_.observe_owned_storage(out);
        lowest_.observe_owned_storage(out);
    }

private:
    double sample(double source, double length, bool advance) {
        const auto requested = series_stats_detail::checked_length(length, "range", max_lookback_);
        const auto n = requested > static_cast<std::uint64_t>(LLONG_MAX)
            ? LLONG_MAX : static_cast<long long>(requested);
        const double high = highest_.sample(source, n, n, advance, true).value;
        const double low = lowest_.sample(source, n, n, advance, false).value;
        if (is_na(high) || is_na(low)) return na<double>();
        return high - low;
    }
    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SeriesCallWindow highest_;
    SeriesCallWindow lowest_;
};

// ta.percentrank(source, length) with a series length: the current source
// ranked among what the source showed on the `length` bars before it, by the
// comparison and the arithmetic of ta::PercentRank.
class SeriesPercentrank {
public:
    SeriesPercentrank() : SeriesPercentrank(WindowCacheScope::current()) {}
    explicit SeriesPercentrank(WindowCacheCapacity cache) : history_(cache, max_lookback_, true) {}
    SeriesPercentrank(const SeriesPercentrank&) = default;
    SeriesPercentrank& operator=(const SeriesPercentrank&) = default;
    double compute(double source, double length) { return update(source, length, true); }
    double recompute(double source, double length) { return update(source, length, false); }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        history_.observe_owned_storage(out);
    }

private:
    double update(double source, double length, bool advance) {
        const std::uint64_t n =
            series_stats_detail::checked_length(length, "percentrank", max_lookback_);
        history_.give(source, advance);
        if (static_cast<std::uint64_t>(history_.chart_bar()) <= n) return na<double>();
        // A source counts once for each of those bars that shows it.
        const auto bars = static_cast<std::int64_t>(n);
        std::int64_t count = 0, newer = 0;
        for (std::size_t back = 1; newer != bars && back < history_.numbers(); ++back) {
            const std::int64_t age = std::min(history_.age(back), bars);
            if (float_band_le(history_.value(back), source)) count += age - newer;
            newer = age;
        }
        return 100.0 * static_cast<double>(count) / static_cast<double>(n);
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    SourceHistory history_;
};

// ta.percentile_linear_interpolation(source, length, percentage) with a
// series length. The percentage is taken on each call, before the length.
class SeriesPercentileLinear {
public:
    SeriesPercentileLinear() : SeriesPercentileLinear(WindowCacheScope::current()) {}
    explicit SeriesPercentileLinear(WindowCacheCapacity cache) : core_(cache) {}
    SeriesPercentileLinear(const SeriesPercentileLinear&) = default;
    SeriesPercentileLinear& operator=(const SeriesPercentileLinear&) = default;
    double compute(double source, double percentage, double length) {
        return update(source, percentage, length, false);
    }
    double recompute(double source, double percentage, double length) {
        return update(source, percentage, length, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        core_.observe_owned_storage(out);
    }

private:
    double update(double source, double percentage, double length, bool replace) {
        percentage = percentile_percentage(percentage, "percentile_linear_interpolation");
        // The window's state does not depend on the percentage, so a replayed
        // call may carry the current one.
        return core_.update(
            "percentile_linear_interpolation", source, length, replace,
            [percentage](ta::PercentileLinearInterpolation& window, double src, bool again) {
                return again ? window.recompute(src, percentage)
                             : window.compute(src, percentage);
            });
    }

    series_stats_detail::EveryCall<ta::PercentileLinearInterpolation> core_;
};

// ta.correlation(source1, source2, length) with a series length.
class SeriesCorrelation {
public:
    SeriesCorrelation() : SeriesCorrelation(WindowCacheScope::current()) {}
    explicit SeriesCorrelation(WindowCacheCapacity cache)
        : window_(series_stats_detail::retained_inputs(max_lookback_), cache) {}
    SeriesCorrelation(const SeriesCorrelation&) = default;
    SeriesCorrelation& operator=(const SeriesCorrelation&) = default;
    double compute(double source1, double source2, double length) {
        return update(source1, source2, length, false);
    }
    double recompute(double source1, double source2, double length) {
        return update(source1, source2, length, true);
    }
    void observe_owned_storage(OwnedStorage& out) const noexcept {
        window_.observe_owned_storage(out);
    }

private:
    double update(double source1, double source2, double length, bool replace) {
        const std::uint64_t requested =
            series_stats_detail::checked_length(length, "correlation", max_lookback_);
        return window_.sample(source1, source2, requested, replace);
    }

    std::int64_t max_lookback_ = ::pineforge::detail::ta_lookback_limit();
    ::pineforge::detail::CorrelationWindow window_;
};

}  // namespace source
}  // namespace pineforge

// Feature macros: one per class above.
#define PINEFORGE_HAS_PINE_SERIES_STDEV 1
#define PINEFORGE_HAS_PINE_SERIES_VARIANCE 1
#define PINEFORGE_HAS_PINE_SERIES_DEV 1
#define PINEFORGE_HAS_PINE_SERIES_RANGE 1
#define PINEFORGE_HAS_PINE_SERIES_MEDIAN 1
#define PINEFORGE_HAS_PINE_SERIES_MODE 1
#define PINEFORGE_HAS_PINE_SERIES_PERCENTRANK 1
#define PINEFORGE_HAS_PINE_SERIES_PERCENTILELINEAR 1
#define PINEFORGE_HAS_PINE_SERIES_CORRELATION 1
#define PINEFORGE_HAS_PINE_SERIES_MATHSUM 1
// The two names of more than one word, also spelled with the word break the
// other feature macros of this layer use.
#define PINEFORGE_HAS_PINE_SERIES_PERCENTILE_LINEAR 1
#define PINEFORGE_HAS_PINE_SERIES_MATH_SUM 1
