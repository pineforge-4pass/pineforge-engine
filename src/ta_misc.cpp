/*
 * ta_misc.cpp — stats + helpers + free functions: Linreg, PercentRank, PercentileNearestRank, PercentileLinearInterpolation, Correlation, BarsSince, ValueWhen, pivot_point_levels, PivotPointLevels
 *
 * Carved out of ta.cpp during the v0.1 file-split (phase 6) so the
 * 66-class TA library becomes navigable. Every class declared in
 * <pineforge/ta.hpp> is implemented in exactly one of the ta_*.cpp
 * partitions.
 */

#include <pineforge/ta.hpp>
#include <pineforge/detail/diagnostic_input.hpp>
#include <pineforge/na.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta_compare_band.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace pineforge {
namespace detail {

double CorrelationWindow::sample(double x, double y, std::uint64_t length, bool replace) {
    if (!length) return 0.0;
    if (replace) {
        if (pushed_x_) x_.pop_back();
        if (pushed_y_) y_.pop_back();
        if (pushed_x_ && pushed_y_) products_.pop_back();
    }
    const auto append = [this](TaSamples& history, double value) {
        if (keep_) append_window_sample(history, value, keep_);
        else history.push_back(value);
    };
    pushed_x_ = !is_na(x);
    pushed_y_ = !is_na(y);
    if (pushed_x_) append(x_, x);
    if (pushed_y_) append(y_, y);
    if (pushed_x_ && pushed_y_) append(products_, x * y);

    // Read each suffix oldest first, preserving the sum order on complete data.
    if (x_.size() < length || y_.size() < length || products_.size() < length)
        return na<double>();
    const auto count = static_cast<std::size_t>(length);
    TaSamples::Iterator xs(x_, x_.size() - count), ys(y_, y_.size() - count);
    TaSamples::Iterator xy(products_, products_.size() - count);
    double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
    for (std::size_t i = 0; i < count; ++i, ++xs, ++ys, ++xy) {
        const double a = *xs, b = *ys;
        sx += a;
        sy += b;
        sxx += a * a;
        syy += b * b;
        sxy += *xy;
    }
    const double n = static_cast<double>(count);
    const double den = std::sqrt((n * sxx - sx * sx) * (n * syy - sy * sy));
    if (den == 0) return 0.0;
    return (n * sxy - sx * sy) / den;
}

}  // namespace detail
namespace ta {

namespace {

double linreg_value(const detail::TaSamples&, int, double);

// The share of the earlier values that are at most the newest one, by the
// tolerant `<=` of ta_compare_band.hpp. Both halves of float_band_le are
// always asked, so that no jump hangs on a price; a difference that is
// infinite or missing lies outside the band by itself.
double percent_rank(const detail::TaSamples& window, int length) {
    if (static_cast<long long>(window.size()) < static_cast<long long>(length) + 1) {
        return na<double>();
    }
    const double current = window.back();
    int count = 0;
    auto value = window.begin();
    for (std::size_t i = 0; i + 1 < window.size(); ++i, ++value) {
        const double held = *value;
        count += (held <= current) | (std::fabs(held - current) <= kFloatCompareBand);
    }
    return ((double)count / (double)length) * 100.0;
}

}  // namespace


// --- Linreg (Linear Regression) ---

Linreg::Linreg(int length) : length_(length) {}

double Linreg::compute(double src, double offset) {
    // A negative length has no window and the value is na on every bar.
    if (length_ < 0) {
        return na<double>();
    }
    detail::append_window_sample(buffer_, src, static_cast<std::size_t>(length_));

    return linreg_value(buffer_, length_, offset);
}

namespace {
double linreg_value(const detail::TaSamples& buffer_, int length_, double offset) {
    int N = (int)buffer_.size();
    if (N < length_) {
        return na<double>();
    }

    double sum_x = 0.0, sum_y = 0.0, sum_xy = 0.0, sum_x2 = 0.0;
    auto value = buffer_.begin();
    for (int i = 0; i < N; ++i, ++value) {
        double y = *value;
        if (is_na(y)) {
            return na<double>();
        }
        double x = (double)i;
        sum_x += x;
        sum_y += y;
        sum_xy += x * y;
        sum_x2 += x * x;
    }

    double denom = N * sum_x2 - sum_x * sum_x;
    if (denom == 0.0) {
        return sum_y / N;
    }

    double slope = (N * sum_xy - sum_x * sum_y) / denom;
    double intercept = (sum_y - slope * sum_x) / N;
    return intercept + slope * (N - 1 - offset);
}
}  // namespace

// --- PercentRank ---

PercentRank::PercentRank(int length) : length_(length) {}

double PercentRank::compute(double src) {
    // Pine parity: keep one slot per bar (na advances the window). Rank counts only
    // non-na values in the lookback, but the denominator is always LENGTH, never the
    // non-na count — even in the partial (na-lead) warmup window. TV tapes prove
    // ta.percentrank emits count/length there (Lab finding 315; trendmatrix pair
    // verified byte-exact 100.0/0/0). Dividing by the valid count (the PineTS model)
    // mismatches TV as soon as count > 0. Once `length` values precede the bar, an
    // na current value (nothing is at most it) and an all-na lookback both count
    // none: 0, not na (tests/fixtures/percentile_window).
    //
    // A negative length has no lookback and no current slot: nothing is kept,
    // and the value is na on every bar. (A length of 0 needs no branch: it
    // keeps the current value alone.)
    if (length_ < 0) {
        return na<double>();
    }
    detail::append_window_sample(buffer_, src, static_cast<std::size_t>(length_) + 1);
    return percent_rank(buffer_, length_);
}

// ============================================================================
// BarsSince
// ============================================================================
// saved_* mirror the initial committed state (see RMA::RMA) so a recompute()
// before the first compute() restores a well-defined pristine state.
BarsSince::BarsSince()
    : count_(0), ever_true_(false),
      saved_count_(0), saved_ever_true_(false) {}

double BarsSince::compute(bool condition) {
    saved_count_ = count_;
    saved_ever_true_ = ever_true_;
    if (condition) {
        ever_true_ = true;
        count_ = 0;
        return 0.0;
    }
    if (!ever_true_) return na<double>();
    count_++;
    return (double)count_;
}

// ============================================================================
// ValueWhen
// ============================================================================

ValueWhen::ValueWhen(int max_occurrence)
    : max_occurrence_(std::max(1LL, static_cast<long long>(max_occurrence) + 1)) {}

double ValueWhen::compute(bool condition, double source, int occurrence) {
    pushed_ = evicted_ = false;
    if (condition) {
        values_.push_front(source);
        pushed_ = true;
        if (static_cast<long long>(values_.size()) > max_occurrence_) {
            evicted_ = true;
            evicted_value_ = values_.back();
            values_.pop_back();
        }
    }
    // Occurrences count from 0 back in time: a negative one does not exist.
    if (occurrence >= 0 && static_cast<std::size_t>(occurrence) < values_.size())
        return values_[occurrence];
    return na<double>();
}

// ============================================================================
// Correlation
// ============================================================================

Correlation::Correlation(int length)
    : length_(static_cast<std::size_t>(std::max(length, 0))),
      window_(length_ + 1, WindowCacheScope::current()) {}

double Correlation::compute(double src1, double src2) {
    return window_.sample(src1, src2, length_, false);
}

// ============================================================================
// PercentileWindow
// ============================================================================

PercentileWindow::PercentileWindow(int length)
    : PercentileWindow(length > 0 ? static_cast<std::size_t>(length) : 0, ObservedLength{}) {}

PercentileWindow::PercentileWindow(std::size_t length, ObservedLength) : length_(length) {
    const auto cache = detail::ta_share(2, 1);
    // Keep the vector's length error for an unrepresentable public result.
    if (!length_ || length_ > ranked_.max_size() ||
        (length_ - 1) / detail::WindowValues<double>::kChunk < cache.page_limit())
        ranked_.reserve(length_);
    else
        paged_.emplace(0, cache);
}

// A checkpoint owns the ranks, not a caller's optional vector export.
// Reserve the full resident length so a later insert cannot double past it.
PercentileWindow::PercentileWindow(const PercentileWindow& other)
    : length_(other.length_), history_(other.history_), paged_(other.paged_),
      last_(other.last_) {
    if (!paged_) {
        ranked_.reserve(length_);
        ranked_ = other.ranked_;
    }
}

PercentileWindow& PercentileWindow::operator=(const PercentileWindow& other) {
    if (this == &other) return *this;
    if (paged_ || other.paged_ || length_ != other.length_)
        return *this = PercentileWindow(other);
    history_ = other.history_;
    ranked_ = other.ranked_;
    last_ = other.last_;
    return *this;
}

void PercentileWindow::update(double src, bool replace) {
    if (!length_) return;
    auto count = history_.size();
    const bool again = replace && count;
    if (again) {
        history_.replace_back(src);
    } else {
        last_.evicted.reset();
        if (count == length_) last_.evicted = history_.front();
        detail::append_window_sample(history_, src, length_);
        if (paged_) {
            if (paged_->size() < history_.size())
                paged_->grow(std::min(length_, history_.capacity()), 0);
        } else {
            ranked_.resize(history_.size());
        }
    }

    // Moving only the interval between the two ranks avoids an extra slot
    // even when the ranks occupy several pages.
    const auto read = [this](std::size_t i) { return paged_ ? (*paged_)[i] : ranked_[i]; };
    const auto write = [this](std::size_t i, double value) {
        if (paged_) paged_->write(i, value);
        else ranked_[i] = value;
    };
    const auto shift = [&](std::size_t from, std::size_t to, double value) {
        for (auto i = from; i > to; --i) write(i, read(i - 1));
        for (auto i = from; i < to; ++i) write(i, read(i + 1));
        write(to, value);
    };
    if (again) {
        // The leaving value can be the only number before a gap that
        // determines where the replacement belongs. Restore it first.
        shift(last_.entered_at, last_.removed_at, last_.evicted.value_or(0.0));
        if (!last_.evicted) --count;
    }

    // Locate the incoming rank with every old value still present.
    std::size_t at = 0;
    while (at < count && !(read(at) >= src)) ++at;
    // Only zero has two bit patterns at the same rank. Keep their arrival
    // order within that rank, without stepping across a gap.
    if (src == 0.0)
        while (at < count && read(at) == src) ++at;
    std::size_t hole = count;
    if (last_.evicted) {
        const double left = *last_.evicted;
        hole = 0;
        while (hole + 1 < count) {
            const double held = read(hole);
            if (std::isnan(left) ? std::isnan(held) : held == left) break;
            ++hole;
        }
        last_.evicted = read(hole);
        if (hole < at) --at;
    }
    shift(hole, at, src);
    last_.entered_at = at;
    last_.removed_at = hole;
}

PercentileWindow::RankedView PercentileWindow::push_paged(double src) {
    update(src, false);
    if (paged_ && !ranked_.empty()) std::vector<double>().swap(ranked_);
    return RankedView(*this);
}

PercentileWindow::RankedView PercentileWindow::repush_paged(double src) {
    update(src, true);
    if (paged_ && !ranked_.empty()) std::vector<double>().swap(ranked_);
    return RankedView(*this);
}

const std::vector<double>* PercentileWindow::export_ranked() {
    if (!length_ || history_.size() < length_) return nullptr;
    if (paged_) {
        ranked_.resize(length_);
        for (std::size_t i = 0; i < length_; ++i) ranked_[i] = (*paged_)[i];
    }
    return &ranked_;
}

const std::vector<double>* PercentileWindow::push(double src) {
    update(src, false);
    return export_ranked();
}

const std::vector<double>* PercentileWindow::repush(double src) {
    update(src, true);
    return export_ranked();
}

namespace {

// Element ceil(pct/100 * n) - 1 of the ranked window, clamped to its ends.
template<class Ranks>
double select_nearest(const Ranks& ranked, double percentage) {
    const auto n = ranked.size();
    if (!n) return na<double>();
    const double rank = std::ceil(percentage / 100.0 * n);
    if (std::isnan(rank)) return ranked[0];
    if (rank >= static_cast<double>(n)) return ranked[n - 1];
    return ranked[static_cast<std::size_t>(std::max(rank, 1.0)) - 1];
}

}  // namespace

double nearest_rank_of(const std::vector<double>* ranked, double percentage) {
    return ranked ? select_nearest(*ranked, percentage) : na<double>();
}

double PercentileWindow::RankedView::nearest_rank(double percentage) const {
    return select_nearest(*this, percentage);
}

// The ranked window read at k = pct/100 * n - 0.5, clamped to [0, n - 1]:
// the two elements around k weighted by its fraction (an na one makes the
// value na, however small its weight), the last element at k = n - 1.
double PercentileWindow::RankedView::linear_interpolation(double percentage) const {
    if (!size_) return na<double>();
    const auto n = size_;
    const double k = std::min(std::max(percentage / 100.0 * n - 0.5, 0.0), n - 1.0);
    if (std::isnan(k)) return na<double>();
    const auto lo = static_cast<std::size_t>(std::floor(k));
    if (lo >= n - 1) return (*this)[n - 1];
    const double frac = k - lo;
    return (*this)[lo] * (1.0 - frac) + (*this)[lo + 1] * frac;
}

// ============================================================================
// PercentileNearestRank
// ============================================================================

PercentileNearestRank::PercentileNearestRank(int length) : window_(length) {}

double PercentileNearestRank::compute(double src, double percentage) {
    return window_.push_paged(src).nearest_rank(percentage);
}

// ============================================================================
// PercentileLinearInterpolation
// ============================================================================

PercentileLinearInterpolation::PercentileLinearInterpolation(int length) : window_(length) {}

double PercentileLinearInterpolation::compute(double src, double percentage) {
    return window_.push_paged(src).linear_interpolation(percentage);
}

// --- Linreg ---
double Linreg::recompute(double src, double offset) {
    if (buffer_.empty()) return compute(src, offset);
    buffer_.replace_back(src);
    return linreg_value(buffer_, length_, offset);
}

// --- PercentRank ---
double PercentRank::recompute(double src) {
    if (buffer_.empty()) return compute(src);
    buffer_.replace_back(src);
    return percent_rank(buffer_, length_);
}

// --- BarsSince ---
double BarsSince::recompute(bool condition) {
    count_ = saved_count_;
    ever_true_ = saved_ever_true_;
    return compute(condition);
}

// --- ValueWhen ---
double ValueWhen::recompute(bool condition, double source, int occurrence) {
    // Take back what this bar's compute() did, then run the bar again. A move
    // takes the list along, and then there is nothing to take back.
    if (!values_.empty()) {
        if (evicted_) values_.push_back(evicted_value_);
        if (pushed_) values_.pop_front();
    }
    return compute(condition, source, occurrence);
}

// --- Correlation ---
double Correlation::recompute(double src1, double src2) {
    return window_.sample(src1, src2, length_, true);
}

// --- PercentileNearestRank ---
double PercentileNearestRank::recompute(double src, double percentage) {
    return window_.repush_paged(src).nearest_rank(percentage);
}

// --- PercentileLinearInterpolation ---
double PercentileLinearInterpolation::recompute(double src, double percentage) {
    return window_.repush_paged(src).linear_interpolation(percentage);
}

// ============================================================================
// pivot_point_levels (free function)
// ============================================================================

namespace {
void pivot_levels_of(PivotLevelsType type, double o, double h, double l, double c,
                     double next_open, double* out);
} // namespace

std::vector<double> pivot_point_levels(const std::string& method,
                                       double high, double low, double close) {
    // Codegen lowers `ta.pivot_point_levels(type, anchor)` to pass the
    // PREVIOUS bar's HLC (`_s_high[1]/_s_low[1]/_s_close[1]`), so the very
    // first bar receives NaN inputs. Mirror Pine's na propagation by
    // returning a vector of 11 NaNs in that case.
    if (is_na(high) || is_na(low) || is_na(close)) {
        return std::vector<double>(11, na<double>());
    }
    double P = (high + low + close) / 3.0;
    std::vector<double> out(11, na<double>());
    out[0] = P;

    const auto code = pineforge::detail::input_code(method);
    if (code == DiagnosticCode::standard_levels) {
        // The anchored form's formulas, operation by operation.
        pivot_levels_of(PivotLevelsType::Traditional, na<double>(), high, low, close,
                        na<double>(), out.data());
        return out;
    }
    if (code == DiagnosticCode::ratio_levels) {
        double range = high - low;
        double S1 = P - 0.382 * range;
        double S2 = P - 0.618 * range;
        double S3 = P - range;
        double R1 = P + 0.382 * range;
        double R2 = P + 0.618 * range;
        double R3 = P + range;
        out[1] = R1; out[2] = S1;
        out[3] = R2; out[4] = S2;
        out[5] = R3; out[6] = S3;
        return out;
    }
    if (code == DiagnosticCode::weighted_levels) {
        P = (high + low + 2.0 * close) / 4.0;
        out[0] = P;
        double S1 = 2.0 * P - high;
        double R1 = 2.0 * P - low;
        double S2 = P - (high - low);
        double R2 = P + (high - low);
        double S3 = P - 2.0 * (high - low);
        double R3 = P + 2.0 * (high - low);
        double S4 = P - 3.0 * (high - low);
        double R4 = P + 3.0 * (high - low);
        out[1] = R1; out[2] = S1;
        out[3] = R2; out[4] = S2;
        out[5] = R3; out[6] = S3;
        out[7] = R4; out[8] = S4;
        return out;
    }
    if (code == DiagnosticCode::range_levels) {
        double S1 = 2.0 * P - high;
        double R1 = 2.0 * P - low;
        double S2 = P - (high - low);
        double R2 = P + (high - low);
        double S3 = P - 2.0 * (high - low);
        double R3 = P + 2.0 * (high - low);
        double S4 = P - 3.0 * (high - low);
        double R4 = P + 3.0 * (high - low);
        out[1] = R1; out[2] = S1;
        out[3] = R2; out[4] = S2;
        out[5] = R3; out[6] = S3;
        out[7] = R4; out[8] = S4;
        return out;
    }
    if (code == DiagnosticCode::directional_levels) {
        double x;
        if (close == high)       x = high + 2.0 * low + close;
        else if (close == low)   x = 2.0 * high + low + close;
        else                     x = high + low + 2.0 * close;
        P  = x / 4.0;
        out[0] = P;
        double S1 = x / 2.0 - high;
        double R1 = x / 2.0 - low;
        out[1] = R1; out[2] = S1;
        return out;
    }
    if (code == DiagnosticCode::close_levels) {
        double r = high - low;
        double S1 = close - r * 1.1 / 12.0;
        double S2 = close - r * 1.1 / 6.0;
        double S3 = close - r * 1.1 / 4.0;
        double S4 = close - r * 1.1 / 2.0;
        double R1 = close + r * 1.1 / 12.0;
        double R2 = close + r * 1.1 / 6.0;
        double R3 = close + r * 1.1 / 4.0;
        double R4 = close + r * 1.1 / 2.0;
        double R5 = low != 0.0 ? (high / low) * close : na<double>();
        double S5 = is_na(R5) ? na<double>() : close - (R5 - close);
        out[1] = R1; out[2] = S1;
        out[3] = R2; out[4] = S2;
        out[5] = R3; out[6] = S3;
        out[7] = R4; out[8] = S4;
        out[9] = R5; out[10] = S5;
        return out;
    }
    // Unknown method: return P and leave absent levels as na.
    return out;
}

std::vector<double> pivot_point_levels(const std::string& method, double open, double high,
                                       double low, double close, double next_open) {
    std::vector<double> out(11);
    pivot_levels_of(pivot_levels_type(method), open, high, low, close, next_open, out.data());
    return out;
}

// ============================================================================
// Pivot point levels of an anchored period
// ============================================================================

namespace {

// The levels of the period (o, h, l, c) -- next_open is the open of the
// period the levels are for, which only Woodie reads -- into out[11], each
// formula evaluated operation by operation as the standard definition spells
// it. A formula missing one of its inputs leaves all eleven na, as the free
// function does for a missing high, low or close.
void pivot_levels_of(PivotLevelsType type, double o, double h, double l, double c,
                     double next_open, double* out) {
    for (int i = 0; i < 11; ++i) out[i] = na<double>();
    switch (type) {
    case PivotLevelsType::Woodie: {
        if (is_na(h) || is_na(l) || is_na(next_open)) return;
        const double P = (h + l + 2.0 * next_open) / 4.0;
        const double R3 = h + 2.0 * (P - l);
        const double S3 = l - 2.0 * (h - P);
        out[0] = P;
        out[1] = 2.0 * P - l;           out[2] = 2.0 * P - h;
        out[3] = P + (h - l);           out[4] = P - (h - l);
        out[5] = R3;                    out[6] = S3;
        out[7] = R3 + (h - l);          out[8] = S3 - (h - l);
        return;
    }
    case PivotLevelsType::DM: {
        if (is_na(o) || is_na(h) || is_na(l) || is_na(c)) return;
        double x;
        if (o == c)      x = h + l + 2.0 * c;
        else if (c > o)  x = 2.0 * h + l + c;
        else             x = 2.0 * l + h + c;
        out[0] = x / 4.0;
        out[1] = x / 2.0 - l;           out[2] = x / 2.0 - h;
        return;
    }
    case PivotLevelsType::Traditional:
    case PivotLevelsType::Fibonacci:
    case PivotLevelsType::Classic:
    case PivotLevelsType::Camarilla:
        break;
    }
    if (is_na(h) || is_na(l) || is_na(c)) return;
    const double P = (h + l + c) / 3.0;
    out[0] = P;
    switch (type) {
    case PivotLevelsType::Traditional:
        out[1] = P * 2.0 - l;                   out[2] = P * 2.0 - h;
        out[3] = P + (h - l);                   out[4] = P - (h - l);
        out[5] = P * 2.0 + (h - 2.0 * l);       out[6] = P * 2.0 - (2.0 * h - l);
        out[7] = P * 3.0 + (h - 3.0 * l);       out[8] = P * 3.0 - (3.0 * h - l);
        out[9] = P * 4.0 + (h - 4.0 * l);       out[10] = P * 4.0 - (4.0 * h - l);
        return;
    case PivotLevelsType::Fibonacci:
        out[1] = P + 0.382 * (h - l);           out[2] = P - 0.382 * (h - l);
        out[3] = P + 0.618 * (h - l);           out[4] = P - 0.618 * (h - l);
        out[5] = P + (h - l);                   out[6] = P - (h - l);
        return;
    case PivotLevelsType::Classic:
        out[1] = 2.0 * P - l;                   out[2] = 2.0 * P - h;
        out[3] = P + (h - l);                   out[4] = P - (h - l);
        out[5] = P + 2.0 * (h - l);             out[6] = P - 2.0 * (h - l);
        out[7] = P + 3.0 * (h - l);             out[8] = P - 3.0 * (h - l);
        return;
    case PivotLevelsType::Camarilla: {
        out[1] = c + 1.1 * (h - l) / 12.0;      out[2] = c - 1.1 * (h - l) / 12.0;
        out[3] = c + 1.1 * (h - l) / 6.0;       out[4] = c - 1.1 * (h - l) / 6.0;
        out[5] = c + 1.1 * (h - l) / 4.0;       out[6] = c - 1.1 * (h - l) / 4.0;
        out[7] = c + 1.1 * (h - l) / 2.0;       out[8] = c - 1.1 * (h - l) / 2.0;
        const double R5 = l != 0.0 ? (h / l) * c : na<double>();
        out[9] = R5;
        out[10] = is_na(R5) ? na<double>() : c - (R5 - c);
        return;
    }
    case PivotLevelsType::Woodie:
    case PivotLevelsType::DM:
        return;
    }
}

} // namespace

PivotLevelsType pivot_levels_type(const std::string& name) {
    switch (pineforge::detail::input_code(name)) {
    case DiagnosticCode::standard_levels: return PivotLevelsType::Traditional;
    case DiagnosticCode::ratio_levels: return PivotLevelsType::Fibonacci;
    case DiagnosticCode::weighted_levels: return PivotLevelsType::Woodie;
    case DiagnosticCode::range_levels: return PivotLevelsType::Classic;
    case DiagnosticCode::directional_levels: return PivotLevelsType::DM;
    case DiagnosticCode::close_levels: return PivotLevelsType::Camarilla;
    default: break;
    }
    throw coded<std::invalid_argument>(
        RunFailureCode::pine_invalid_argument,
        {{"function", DiagnosticCode::pivot_levels}, {"argument", DiagnosticCode::kind},
         {"rule", "unknown_option"}},
        "pivot point levels: unknown type '" + name + "'");
}

void PivotPointLevels::Period::enter(double o, double h, double l, double c) {
    if (is_na(open) && !is_na(o)) open = o;
    if (!is_na(h) && (is_na(high) || h > high)) high = h;
    if (!is_na(l) && (is_na(low) || l < low)) low = l;
    if (!is_na(c)) close = c;
}

PivotPointLevels::Levels PivotPointLevels::no_levels() {
    Levels levels;
    for (double& v : levels.v) v = na<double>();
    return levels;
}

std::vector<double> PivotPointLevels::compute(PivotLevelsType type, bool anchor, bool developing,
                                              double open, double high, double low, double close) {
    if (developing && type == PivotLevelsType::Woodie) {
        throw coded<std::runtime_error>(
            RunFailureCode::pine_invalid_argument,
            {{"function", DiagnosticCode::pivot_levels}, {"argument", "developing"},
             {"rule", "unsupported_combination"}},
            "pivot point levels: the Woodie type has no developing levels (a Woodie "
            "period's levels need the open of the period after it)");
    }
    saved_period_ = period_;
    saved_held_ = held_;
    if (anchor) {
        // This bar closes the period in progress and opens the next one: the
        // held levels are the closed period's, with this bar's open as the
        // open of the period they are for.
        pivot_levels_of(type, period_.open, period_.high, period_.low, period_.close, open,
                        held_.v);
        period_ = Period{};
    }
    period_.enter(open, high, low, close);
    if (!developing) return std::vector<double>(held_.v, held_.v + 11);
    std::vector<double> out(11);
    pivot_levels_of(type, period_.open, period_.high, period_.low, period_.close, na<double>(),
                    out.data());
    return out;
}

std::vector<double> PivotPointLevels::recompute(PivotLevelsType type, bool anchor, bool developing,
                                                double open, double high, double low,
                                                double close) {
    period_ = saved_period_;
    held_ = saved_held_;
    return compute(type, anchor, developing, open, high, low, close);
}

std::vector<double> PivotPointLevels::compute(const std::string& type, bool anchor, bool developing,
                                              double open, double high, double low, double close) {
    return compute(pivot_levels_type(type), anchor, developing, open, high, low, close);
}

std::vector<double> PivotPointLevels::recompute(const std::string& type, bool anchor,
                                                bool developing, double open, double high,
                                                double low, double close) {
    return recompute(pivot_levels_type(type), anchor, developing, open, high, low, close);
}

} // namespace ta
} // namespace pineforge
