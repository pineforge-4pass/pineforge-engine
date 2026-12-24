/*
 * pine_ta_length.cpp — ta.* calls whose length is not a constant: checked
 * simple lengths, series-length window extremes, the first-execution
 * supertrend factor. The TradingView rules and their tapes are documented in
 * <pineforge/source/pine_ta_length.hpp>.
 */

#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta_compare_band.hpp>
#include "window_sum_expansion.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

namespace pineforge {
namespace source {

namespace {

// Use the run-failure prefix for both evaluated calls and validation before
// an evaluation context exists.
[[noreturn]] void length_not_positive(long long value, const char* function,
                                      const char* argument) {
    throw coded<std::runtime_error>(
        RunFailureCode::pine_invalid_argument,
        {{"function", function},
         {"argument", argument},
         {"rule", "must_be_positive"}},
        run_error_bar_prefix() + "Invalid value of the '" + argument +
            "' argument (" + std::to_string(value) + ") in the '" +
            function + "' function. It must be > 0.");
}

[[noreturn]] void length_na(const char* function, const char* argument) {
    throw coded<std::runtime_error>(
        RunFailureCode::pine_invalid_argument,
        {{"function", function},
         {"argument", argument},
         {"rule", "must_not_be_na"}},
        run_error_bar_prefix() + "Invalid value of the '" + argument +
            "' argument in the '" + function +
            "' function. It must not be na");
}

[[noreturn]] void max_bars_back_exceeded(std::uint64_t offset, std::int64_t maximum,
                                         bool beyond_uint64 = false) {
    throw coded<std::runtime_error>(
        RunFailureCode::pine_runtime_limit,
        {{"limit", "max_bars_back"}, {"max", maximum}},
        run_error_bar_prefix() +
        "The script attempts to reference historical data that is too far from "
        "the current bar (" + (beyond_uint64 ? "more than " : "") + std::to_string(offset) +
        " bars back). The historical buffer's limit is " +
        std::to_string(maximum) + " bars.");
}

void check_lookback(long long length, const char* function, std::int64_t maximum) {
    if (length <= 0) length_not_positive(length, function, "length");
    if (maximum != 0 && length - 1 > maximum) max_bars_back_exceeded(length - 1, maximum);
}

constexpr std::size_t kMaxHistorySlots = std::numeric_limits<std::size_t>::max() / sizeof(double);

// A limit beyond addressable storage cannot cause eviction. The byte extent
// check in grow_history still refuses a physical allocation that cannot fit.
std::size_t history_limit(std::int64_t maximum) {
    if (maximum == 0 || static_cast<std::uint64_t>(maximum) >= kMaxHistorySlots)
        return 0;
    return static_cast<std::size_t>(maximum) + 1;
}

std::size_t grow_history(std::size_t current, std::size_t minimum, std::size_t limit) {
    if (minimum > kMaxHistorySlots)
        throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
            {{"resource", "layout"}}, "history byte extent is not representable");
    const auto grown = current ? std::min(kMaxHistorySlots, 2 * current) : HeldHistory::kChunk;
    return std::min(limit ? limit : kMaxHistorySlots, std::max(minimum, grown));
}

// A Pine int length carried as a double: na stays na, anything else
// truncates toward zero (Pine's int()), saturating far outside any window.
bool length_value(double value, long long& out) {
    if (is_na(value)) return false;
    const double t = std::trunc(value);
    if (t > 1e15) out = static_cast<long long>(1e15);
    else if (t < -1e15) out = static_cast<long long>(-1e15);
    else out = static_cast<long long>(t);
    return true;
}

// Print whole numbers without a decimal point in argument errors.
std::string shown_number(double value) {
    char text[64];
    if (value == std::trunc(value) && std::fabs(value) < 1e15) {
        std::snprintf(text, sizeof text, "%lld", static_cast<long long>(value));
    } else {
        std::snprintf(text, sizeof text, "%.15g", value);
    }
    return text;
}

[[noreturn]] void factor_not_positive(double factor) {
    throw coded<std::runtime_error>(
        RunFailureCode::pine_invalid_argument,
        {{"function", "supertrend"},
         {"argument", "factor"},
         {"rule", "must_be_positive"}},
        run_error_bar_prefix() + "Invalid value of the 'factor' argument (" +
            shown_number(factor) + ") in the 'supertrend' function. It must be > 0.");
}

}  // namespace

// --- simple lengths ---

int simple_ta_length(double value, const char* function, const char* argument) {
    long long length = 0;
    if (!length_value(value, length)) length_na(function, argument);
    if (length <= 0) length_not_positive(length, function, argument);
    return length > INT_MAX ? INT_MAX : static_cast<int>(length);
}

int simple_ta_length(int value, const char* function, const char* argument) {
    if (is_na(value)) length_na(function, argument);
    if (value <= 0) length_not_positive(value, function, argument);
    return value;
}

int simple_ta_length(std::int64_t value, const char* function, const char* argument) {
    if (is_na(value)) length_na(function, argument);
    if (value <= 0) length_not_positive(value, function, argument);
    return value > INT_MAX ? INT_MAX : static_cast<int>(value);
}

// --- HeldHistory ---

void HeldHistory::ensure_slots(std::size_t minimum, std::size_t keep) {
    if (minimum <= values_.size()) return;
    // The existing whole-chunk retirement can retain keep + kChunk - 1
    // members. Grow in whole chunks, leaving room for that write.
    const std::size_t max_chunks = kMaxHistorySlots / kChunk;
    if (minimum > max_chunks * kChunk)
        throw coded<std::length_error>(RunFailureCode::scratch_capacity_exceeded,
            {{"resource", "layout"}}, "history byte extent is not representable");
    const auto needed = minimum / kChunk + (minimum % kChunk != 0);
    const auto limit = keep == 0 ? max_chunks : keep / kChunk + (keep % kChunk != 0) + 1;
    const auto chunks = std::max(needed, std::min(std::min(limit, max_chunks),
        2 * (values_.size() / kChunk)));
    const std::size_t slots = chunks * kChunk;
    ::pineforge::detail::WindowValues<double> next(slots, na<double>(), values_.cache_capacity());
    for (long long i = 0; i < count_; ++i)
        next.write(static_cast<std::size_t>(i), at(first_bar_ + i));
    values_ = std::move(next);
    head_ = 0;
}

std::size_t HeldHistory::slot(std::size_t offset) const {
    const auto remaining = values_.size() - head_;
    return offset >= remaining ? offset - remaining : head_ + offset;
}

void HeldHistory::push(double value, std::size_t keep) {
    ensure_slots(static_cast<std::size_t>(count_) + 1, keep);
    values_.write(slot(static_cast<std::size_t>(count_)), value);
    ++count_;
}

void HeldHistory::drop_front_chunks(std::size_t keep) {
    if (keep == 0) return;
    while (count_ > static_cast<long long>(kChunk) &&
           static_cast<std::uint64_t>(count_ - static_cast<long long>(kChunk)) >= keep) {
        values_.retire_page(head_ / kChunk);
        head_ = slot(kChunk);
        count_ -= static_cast<long long>(kChunk);
        first_bar_ += static_cast<long long>(kChunk);
    }
}

void HeldHistory::write(long long bar, double value, std::size_t keep) {
    if (count_ == 0) {
        first_bar_ = bar;
        push(value, keep);
        return;
    }
    const long long last = last_bar();
    if (bar < last) return;           // an earlier bar is never rewritten
    if (bar == last) {
        values_.write(slot(static_cast<std::size_t>(count_ - 1)), value);
        return;
    }
    // Skipped bars hold the last value. With a cap, a longer gap restarts
    // the history at the first bar the window could still read.
    const double held = at(last);
    long long gap = bar - last - 1;
    if (keep != 0 && static_cast<std::uint64_t>(gap) >= keep) {
        values_.reset(values_.size(), na<double>());
        head_ = 0;
        count_ = 0;
        first_bar_ = bar - static_cast<long long>(keep);
        gap = static_cast<long long>(keep);
    }
    for (long long i = 0; i < gap; ++i) {
        push(held, keep);
        // Retiring complete chunks during the gap yields the same final base
        // as retiring after it, and keeps the physical ring bounded.
        drop_front_chunks(keep);
    }
    push(value, keep);
    drop_front_chunks(keep);
}

double HeldHistory::at(long long bar) const {
    return values_.read(slot(static_cast<std::size_t>(bar - first_bar_)));
}

// --- SeriesWindowExtreme ---

SeriesWindowExtreme::SeriesWindowExtreme(WindowCacheCapacity cache)
    : history_(history_limit(max_lookback_), cache) {}

SeriesWindowExtreme::Result SeriesWindowExtreme::update(double src, long long length,
                                                        bool advance, bool want_max,
                                                        const char* function) {
    check_lookback(length, function, max_lookback_);
    const auto result = history_.sample(src, length, 1, advance, want_max);
    return {result.value, is_na(result.value) ? na<double>() : -static_cast<double>(result.bars_back)};
}

namespace {

std::uint64_t series_length(double length, const char* function, std::int64_t maximum) {
    if (!(length >= 1.0)) {
        long long value = 0;
        // TradingView reports an na length as 0 (RE10001).
        length_value(length, value);
        length_not_positive(value, function, "length");
    }
    if (length >= 0x1p64) {
        constexpr auto last = std::numeric_limits<std::uint64_t>::max();
        if (maximum != 0) max_bars_back_exceeded(last, maximum, length > 0x1p64);
        return last;
    }
    // The unsigned conversion preserves the integer part, including 2^63.
    const auto requested = static_cast<std::uint64_t>(length);
    if (maximum != 0 && requested - 1 > static_cast<std::uint64_t>(maximum))
        max_bars_back_exceeded(requested - 1, maximum);
    return requested;
}

}  // namespace

SeriesWindowExtreme::Result SeriesWindowExtreme::update_series(
        double src, double length, bool advance, bool want_max, const char* function) {
    const auto requested = series_length(length, function, max_lookback_);
    const auto window = std::min(requested, static_cast<std::uint64_t>(LLONG_MAX));
    return update(src, static_cast<long long>(window), advance, want_max, function);
}

double SeriesWindowExtreme::pivot(double src, double left, double right, bool advance,
                                  bool want_max, const char* function) {
    long long before = 0, after = 0;
    const bool strengths = length_value(left, before) && length_value(right, after)
        && before >= 0 && after >= 0;
    // A call without them still gives its source.
    const auto extreme = update(src, strengths ? before + after + 1 : 1, advance, want_max, function);
    return strengths && extreme.offset == -static_cast<double>(after) ? extreme.value : na<double>();
}

double SeriesHighest::compute(double src, double length) {
    return core_.update_series(src, length, true, true, "highest").value;
}
double SeriesHighest::recompute(double src, double length) {
    return core_.update_series(src, length, false, true, "highest").value;
}
double SeriesLowest::compute(double src, double length) {
    return core_.update_series(src, length, true, false, "lowest").value;
}
double SeriesLowest::recompute(double src, double length) {
    return core_.update_series(src, length, false, false, "lowest").value;
}
double SeriesHighestBars::compute(double src, double length) {
    return core_.update_series(src, length, true, true, "highestbars").offset;
}
double SeriesHighestBars::recompute(double src, double length) {
    return core_.update_series(src, length, false, true, "highestbars").offset;
}
double SeriesLowestBars::compute(double src, double length) {
    return core_.update_series(src, length, true, false, "lowestbars").offset;
}
double SeriesLowestBars::recompute(double src, double length) {
    return core_.update_series(src, length, false, false, "lowestbars").offset;
}
double SeriesPivotHigh::compute(double src, double left, double right) {
    return core_.pivot(src, left, right, true, true, "pivothigh");
}
double SeriesPivotHigh::recompute(double src, double left, double right) {
    return core_.pivot(src, left, right, false, true, "pivothigh");
}
double SeriesPivotLow::compute(double src, double left, double right) {
    return core_.pivot(src, left, right, true, false, "pivotlow");
}
double SeriesPivotLow::recompute(double src, double left, double right) {
    return core_.pivot(src, left, right, false, false, "pivotlow");
}

// --- SeriesPercentileNearestRank ---

double SeriesPercentileNearestRank::evaluate(double src, std::uint64_t length,
                                              double percentage, bool replace) {
    const bool again = replace && !history_.empty();
    if (again) history_.replace_back(src);
    else {
        const auto limit = history_limit(max_lookback_);
        if (limit) ::pineforge::detail::append_window_sample(history_, src, limit);
        else history_.push_back(src);
    }
    // The eventual window is replayed in the same append order. Avoid
    // allocating or ranking a requested window before it has enough samples.
    if (length > history_.size()) {
        window_.reset();
        return na<double>();
    }
    const auto size = static_cast<std::size_t>(length);
    // The source still enters the window when there is no rank to select.
    const auto select = [percentage](const ta::PercentileWindow::RankedView& ranked) {
        return is_na(percentage) ? na<double>() : ranked.nearest_rank(percentage);
    };
    if (window_ && window_length_ == size)
        return select(again ? window_->repush_paged(src) : window_->push_paged(src));

    {
        const WindowCacheScope scope(cache_);
        window_.emplace(size, ta::PercentileWindow::ObservedLength{});
    }
    window_length_ = size;
    const std::size_t before = history_.size() - 1;
    for (std::size_t offset = history_.size() - size; offset != before; ++offset)
        window_->push_paged(history_[offset]);
    return select(window_->push_paged(src));
}

double SeriesPercentileNearestRank::compute(double src, double length, double percentage) {
    percentile_percentage(percentage, "percentile_nearest_rank");
    const auto requested = series_length(length, "percentile_nearest_rank", max_lookback_);
    return evaluate(src, requested, percentage, false);
}

double SeriesPercentileNearestRank::recompute(double src, double length, double percentage) {
    percentile_percentage(percentage, "percentile_nearest_rank");
    const auto requested = series_length(length, "percentile_nearest_rank", max_lookback_);
    return evaluate(src, requested, percentage, true);
}

void SeriesPercentileNearestRank::observe_owned_storage(OwnedStorage& out) const noexcept {
    observe_owned_members(out, history_, window_);
}

// --- PineSupertrend ---

// Only the first factor is checked: an na one is accepted (and read as na),
// zero or a negative one stops the run on the first execution (tv/edge
// st-factor-zero / -neg: RE10001 on bar 0); a later 0 or -2 is never read
// (st-factor-zero-later, 60/60 equal to factor 3). The check itself is
// supertrend_first_execution_period, at the end.
ta::Supertrend& PineSupertrend::bound(double factor, double atr_period) {
    if (!object_) object_.emplace(factor, supertrend_first_execution_period(factor, atr_period));
    return *object_;
}

ta::SupertrendResult PineSupertrend::compute(double factor, double atr_period, double high,
                                             double low, double close) {
    return bound(factor, atr_period).compute(high, low, close);
}

ta::SupertrendResult PineSupertrend::recompute(double factor, double atr_period, double high,
                                               double low, double close) {
    return bound(factor, atr_period).recompute(high, low, close);
}

// --- SeriesSma ---

std::uint64_t SeriesSma::checked_length(double current_length) const {
    if (!std::isfinite(current_length)) length_na("sma", "length");
    return series_length(current_length, "sma", max_lookback_);
}

void SeriesSma::ensure_capacity(std::size_t count) {
    if (count <= history_.size()) return;
    const auto capacity = grow_history(history_.size(), count, history_limit(max_lookback_));
    // Growing storage has never wrapped, so the old prefix indices (including
    // the rollback checkpoint) stay valid after the copy.
    ::pineforge::detail::WindowValues<double> next(capacity, na<double>(), history_.cache_capacity());
    for (std::size_t i = 0; i < count_; ++i)
        next.write(i, history_.read(i));
    history_ = std::move(next);
}

double SeriesSma::update(double source, std::uint64_t length, bool replace, Output output) {
    const bool push = !is_na(source);
    const auto head = replace ? pre_update_head_ : head_;
    const auto count = replace ? pre_update_count_ : count_;
    const auto limit = history_limit(max_lookback_);
    const bool full = limit && count == limit;
    const double oldest = replace ? pre_update_evicted_
                                  : (full ? history_.read(head) : na<double>());
    // Offset one is the newest pre-bar source. At the cap, the oldest
    // may already have been overwritten by the provisional bar.
    const auto prior = [&](std::size_t back) {
        if (full && back == count) return oldest;
        return history_.read(back <= head ? head - back : history_.size() - (back - head));
    };

    Window next = replace ? pre_update_active_ : active_;
    const auto keep = static_cast<std::size_t>(std::min<std::uint64_t>(count, length - push));
    const auto add = [&](double value) {
        ::pineforge::detail::add_window_value(next.sum, next.correction, value);
    };
    // Adjust the previous suffix oldest first, even during warm-up.
    for (auto back = next.count; back > keep; --back)
        add(-prior(back));
    for (auto back = keep; back > next.count; --back)
        add(prior(back));
    next.count = keep + push;
    if (output == Output::ReplaySum && next.count == length) {
        // math.sum rounds a new length by replaying its retained sources.
        // Retire the adjusted total first: finite sums cancel exactly, but
        // a non-finite sum leaves NaN, including on an overflowing removal.
        const double total = next.sum + next.correction;
        next.sum = total - total;
        next.correction = 0.0;
        for (auto back = keep; back > 0; --back) add(prior(back));
    }
    if (push) add(source);

    // Complete all reads, growth and the single required write before
    // publishing either the logical window or the rewind record.
    if (push) {
        if (!full) ensure_capacity(count + 1);
        history_.write(head, source);
    } else if (replace && full && current_pushed_) {
        history_.write(head, oldest);
    }
    if (!replace) {
        pre_update_head_ = head;
        pre_update_count_ = count;
        pre_update_evicted_ = oldest;
        pre_update_active_ = active_;
    }
    const auto next_head = head + push;
    head_ = next_head == limit ? 0 : next_head;
    count_ = count + (push && !full);
    current_pushed_ = push;
    active_ = next;
    if (next.count != length) return na<double>();
    const double sum = next.sum + next.correction;
    return output == Output::Mean ? sum / static_cast<double>(length) : sum;
}

double SeriesSma::compute(double source, double current_length) {
    return update(source, checked_length(current_length), false);
}

double SeriesSma::recompute(double source, double current_length) {
    return update(source, checked_length(current_length), true);
}

// --- ta.supertrend's first-execution check ---

// atrPeriod first, then the factor: the order PineSupertrend::compute always
// checked them in, so a call with both invalid reports atrPeriod.
int supertrend_first_execution_period(double factor, double atr_period) {
    const int period = simple_ta_length(atr_period, "supertrend", "atrPeriod");
    if (!is_na(factor) && factor <= 0.0) factor_not_positive(factor);
    return period;
}

// --- PineDmiReference ---

PineDmiReference::PineDmiReference(int di_length, int adx_smoothing)
    : rma_plus_(di_length), rma_minus_(di_length), rma_tr_(di_length),
      rma_adx_(adx_smoothing) {}

ta::DMIResult PineDmiReference::compute(double high, double low, double close) {
    return sample(high, low, close, true);
}

ta::DMIResult PineDmiReference::sample(double high, double low, double close, bool advance) {
    if (close_.step(advance)) {
        saved_state_ = state_;
        rma_plus_.save();
        rma_minus_.save();
        rma_tr_.save();
        rma_adx_.save();
    } else {
        state_ = saved_state_;
        rma_plus_.restore();
        rma_minus_.restore();
        rma_tr_.restore();
        rma_adx_.restore();
    }

    ta::DMIResult result{na<double>(), na<double>(), na<double>()};
    if (is_na(high) || is_na(low) || is_na(close)) return result;

    // The true range, the directional movements and their averages, written
    // as ta::DMI::sample writes them so both give the same bits.
    const double prev_close = close_.value();
    const double tr = is_na(prev_close) ? prev_close
        : std::max({high - low, std::abs(high - prev_close), std::abs(low - prev_close)});
    const double smoothed_tr = rma_tr_.compute(tr);
    close_.give(close);
    const double up_move = high - state_.prev_high;
    const double down_move = state_.prev_low - low;
    state_.prev_high = high;
    state_.prev_low = low;
    if (is_na(up_move)) return result;
    const double plus_dm = (float_band_gt(up_move, down_move)
                            && float_band_gt(up_move, 0.0)) ? up_move : 0.0;
    const double minus_dm = (float_band_gt(down_move, up_move)
                             && float_band_gt(down_move, 0.0)) ? down_move : 0.0;
    const double smoothed_plus = rma_plus_.compute(plus_dm);
    const double smoothed_minus = rma_minus_.compute(minus_dm);

    // fixnan(100 * rma(DM) / rma(TR)): the quotient is na while an average
    // is na and on a zero averaged range, and an na quotient keeps the last
    // value it had.
    const auto quotient = [smoothed_tr](double smoothed_dm) {
        if (is_na(smoothed_dm) || is_na(smoothed_tr) || smoothed_tr == 0.0) return na<double>();
        return 100.0 * smoothed_dm / smoothed_tr;
    };
    const double plus = quotient(smoothed_plus);
    const double minus = quotient(smoothed_minus);
    if (!is_na(plus)) state_.held_plus = plus;
    if (!is_na(minus)) state_.held_minus = minus;
    // Nothing to hold yet: three na, and ADX gets no input.
    if (is_na(state_.held_plus) || is_na(state_.held_minus)) return result;

    result.diplus = state_.held_plus;
    result.diminus = state_.held_minus;
    // sum == 0 ? 1 : sum, compared exactly as ta::DMI compares its sum (a
    // banded test of the sum is held until a TradingView capture decides it).
    const double di_sum = result.diplus + result.diminus;
    const double divisor = di_sum == 0.0 ? 1.0 : di_sum;
    result.adx = rma_adx_.compute(100.0 * std::abs(result.diplus - result.diminus) / divisor);
    return result;
}

ta::DMIResult PineDmiReference::recompute(double high, double low, double close) {
    return sample(high, low, close, false);
}

// --- PineSar ---

// ta::SAR::compute statement for statement, but for the start, the bars that skip
// the call and the five relational comparisons, which are Pine's (float_band_gt /
// float_band_lt).
double PineSar::sample(double high, double low, double close, bool advance) {
    if (const long long bars = bar_.step(advance)) {
        if (bars > 1) {
            // The bars between show the last call's high and low, two bars back as well.
            state_.prev_prev_high = state_.prev_high;
            state_.prev_prev_low = state_.prev_low;
        }
        saved_state_ = state_;
    } else {
        state_ = saved_state_;
    }
    if (is_na(high) || is_na(low) || is_na(close)) return na<double>();
    State& s = state_;
    if (is_na(s.prev_close)) {
        s.prev_high = high;
        s.prev_low = low;
        s.prev_close = close;
        return na<double>();
    }

    bool first_trend_bar = false;
    if (!s.initialized) {
        // Only the second bar starts the line. A call that comes later has none.
        if (ta::bar_context().installed && bar_.bars() != 2) return na<double>();
        s.initialized = true;
        s.is_long = float_band_gt(close, s.prev_close);
        s.ep = s.is_long ? high : low;
        s.sar = s.is_long ? s.prev_low : s.prev_high;
        s.af = start_;
        first_trend_bar = true;
    }

    double sar = s.sar + s.af * (s.ep - s.sar);

    if (s.is_long) {
        if (float_band_gt(sar, low)) {
            first_trend_bar = true;
            s.is_long = false;
            sar = std::max(high, s.ep);
            s.af = start_;
            s.ep = low;
        }
    } else if (float_band_lt(sar, high)) {
        first_trend_bar = true;
        s.is_long = true;
        sar = std::min(low, s.ep);
        s.af = start_;
        s.ep = high;
    }

    if (!first_trend_bar) {
        if (s.is_long) {
            if (float_band_gt(high, s.ep)) {
                s.ep = high;
                s.af = std::min(s.af + increment_, maximum_);
            }
        } else if (float_band_lt(low, s.ep)) {
            s.ep = low;
            s.af = std::min(s.af + increment_, maximum_);
        }
    }

    // The line stays behind the previous two bars' lows (long) or highs (short).
    if (s.is_long) {
        if (!is_na(s.prev_low)) sar = std::min(sar, s.prev_low);
        if (!is_na(s.prev_prev_low)) sar = std::min(sar, s.prev_prev_low);
    } else {
        if (!is_na(s.prev_high)) sar = std::max(sar, s.prev_high);
        if (!is_na(s.prev_prev_high)) sar = std::max(sar, s.prev_prev_high);
    }

    s.sar = sar;
    s.prev_prev_high = s.prev_high;
    s.prev_prev_low = s.prev_low;
    s.prev_high = high;
    s.prev_low = low;
    s.prev_close = close;
    return sar;
}

double PineSar::compute(double high, double low, double close) {
    return sample(high, low, close, true);
}

double PineSar::recompute(double high, double low, double close) {
    return sample(high, low, close, false);
}

// --- TradingView's wording of a length error ---

namespace {

bool same_name(const char* a, const char* b) noexcept {
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

// The calls whose error TradingView does not word with the signature's
// argument name, the call's own function name and ">": the observation
// documented at PineLengthWording. A function and argument are matched as
// generated code spells them.
struct LengthWordingRow {
    const char* function;
    const char* argument;
    PineLengthWording shown;
};
constexpr LengthWordingRow kLengthWording[] = {
    {"rsi", "length", {"", "rsi", "y", ">"}},
    {"atr", "length", {"'atr'->", "rma", "length", ">"}},
    {"vwma", "length", {"'vwma'->", "sma", "length", ">"}},
    {"stdev", "length", {"'stdev'->", "variance", "length", ">"}},
    {"dmi", "diLength", {"", "dmi", "DI Length", ">"}},
    {"dmi", "adxSmoothing", {"", "dmi", "ADX Smoothing", "greater than"}},
};

}  // namespace

PineLengthWording pine_length_wording(const char* function, const char* argument) noexcept {
    for (const LengthWordingRow& row : kLengthWording) {
        if (same_name(function, row.function) && same_name(argument, row.argument)) {
            return row.shown;
        }
    }
    return PineLengthWording{"", function, argument, ">"};
}

// --- the length check of the checked fixed-length adapters ---

// simple_ta_length's rules and coded failure for a double, with the text
// worded as TradingView words it for the call (pine_length_wording). The
// value is printed as length_not_positive prints it. simple_ta_length itself
// does not come here: its text stays the one it always gave.
int fixed_ta_length(double value, const char* function, const char* argument) {
    long long length = 0;
    const bool present = length_value(value, length);
    if (present && length > 0) return length > INT_MAX ? INT_MAX : static_cast<int>(length);
    const PineLengthWording tv = pine_length_wording(function, argument);
    if (!present) {
        throw coded<std::runtime_error>(
            RunFailureCode::pine_invalid_argument,
            {{"function", function},
             {"argument", argument},
             {"rule", "must_not_be_na"}},
            run_error_bar_prefix() + "Invalid value of the '" + tv.argument +
                "' argument in the " + tv.caller + "'" + tv.function +
                "' function. It must not be na");
    }
    char shown[32];
    std::snprintf(shown, sizeof shown, "%lld", length);
    throw coded<std::runtime_error>(
        RunFailureCode::pine_invalid_argument,
        {{"function", function},
         {"argument", argument},
         {"rule", "must_be_positive"}},
        run_error_bar_prefix() + "Invalid value of the '" + tv.argument +
            "' argument (" + shown + ") in the " + tv.caller + "'" + tv.function +
            "' function. It must be " + tv.relation + " 0.");
}

double percentile_percentage(double percentage, const char* function) {
    if (is_na(percentage)) return na<double>();
    if (percentage >= 0.0 && percentage <= 100.0) return percentage;
    throw coded<std::runtime_error>(
        RunFailureCode::pine_invalid_argument,
        {{"function", function},
         {"argument", "percentage"},
         {"rule", percentage > 100.0 ? "must_not_exceed_100" : "must_be_positive"}},
        run_error_bar_prefix() + "Invalid value of the 'percentage' argument (" +
            shown_number(percentage) + ") in the '" + function +
            "' function. It must be in the range [0..100].");
}

SeriesRange::SeriesRange(WindowCacheCapacity cache)
    : highest_(history_limit(max_lookback_), cache), lowest_(history_limit(max_lookback_), cache) {}

}  // namespace source
}  // namespace pineforge
