// Differential and allocation checks for the TA window implementations.
//
// Every reference below is deliberately local to this test and uses a
// straightforward implementation. The production result is compared
// as a double bit pattern; any NaN is compared as NA.

#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/na.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <array>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <unordered_map>
#include <vector>

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;

std::uint64_t bits(double value) {
    std::uint64_t out = 0;
    std::memcpy(&out, &value, sizeof out);
    return out;
}

bool exact(double actual, double expected) {
    if (is_na(actual) || is_na(expected)) return is_na(actual) && is_na(expected);
    return bits(actual) == bits(expected);
}

void check_value(double actual, double expected, const char* name, int length, int bar) {
    ++checks;
    if (exact(actual, expected)) return;
    std::printf("FAIL %s length=%d bar=%d got=0x%016llx expected=0x%016llx\n",
                name, length, bar,
                static_cast<unsigned long long>(bits(actual)),
                static_cast<unsigned long long>(bits(expected)));
    ++failures;
}

void check_true(bool value, const char* name) {
    ++checks;
    if (value) return;
    std::printf("FAIL %s\n", name);
    ++failures;
}

void check_count(int compared, int expected, const char* name, int length) {
    char label[96];
    std::snprintf(label, sizeof(label), "%s length=%d compared nonzero", name, length);
    check_true(compared > 0, label);
    std::snprintf(label, sizeof(label), "%s length=%d compared count", name, length);
    check_true(compared == expected, label);
}

const std::array<int, 4> kLengths = {1, 2, 5, 6};
const std::array<double, 18> kSeries = {
    3.0, 1.0, 1.0, na<double>(), 2.0, 5.0, 2.0, -0.0, 0.0,
    4.0, na<double>(), 4.0, 1.0, 6.0, 1.0, 2.0, 2.0, 7.0,
};

constexpr int kSeededBars = 4096;
constexpr int kGapPeriod = 13;
constexpr double kLinregOffset = 2.0;

std::array<double, kSeededBars> seeded_series() {
    // xorshift32, seed 0x6d2b79f5, shifts (13, 17, 5), unsigned wraparound.
    // Use the high 16 bits modulo this small alphabet; both zero signs have
    // extra weight to put them at the median rank and make them Mode winners.
    // Every thirteenth bar is NA, independent of the PRNG.
    const std::array<double, 22> alphabet = {
        -4.0, -3.0, -2.0, -1.0, -0.0, 0.0, -0.0, 0.0, -0.0, 0.0, 1.0,
        2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0,
    };
    // On libstdc++, sort preserves the three zeros' order in this five-value
    // prefix, whereas nth_element selects +0 at rank 2 instead of -0.
    // Its first three values also give Mode a winning first key of -0.
    const std::array<double, 5> prefix = {1.0, -0.0, 0.0, -0.0, 1.0};
    std::array<double, kSeededBars> series{};
    std::uint32_t state = 0x6d2b79f5u;
    for (int bar = 0; bar < kSeededBars; ++bar) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        series[bar] = alphabet[(state >> 16) % alphabet.size()];
        if (bar % kGapPeriod == kGapPeriod - 1) series[bar] = na<double>();
        if (bar < static_cast<int>(prefix.size())) series[bar] = prefix[bar];
    }
    // Surround the first 17*17 scheduled gaps with every ordered finite pair.
    // The withdrawn provisional sample must never separate these neighbours,
    // including when the surrounding values tie for the most occurrences.
    static_assert(kSeededBars > 17 * 17 * kGapPeriod, "finite pair coverage fits the series");
    int pair = 0;
    for (int left = -4; left <= 12; ++left) {
        for (int right = -4; right <= 12; ++right) {
            const int gap = kGapPeriod * (++pair) - 1;
            series[gap - 1] = static_cast<double>(left);
            series[gap + 1] = static_cast<double>(right);
        }
    }
    return series;
}

double volume_at(int bar) {
    return bar == 10 ? na<double>() : 100.0 + 3.0 * bar;
}

bool ref_band_eq(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return false;
    return a == b
        || (std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= 1e-10);
}

bool ref_band_gt(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return false;
    return a > b && !ref_band_eq(a, b);
}

bool ref_band_lt(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return false;
    return a < b && !ref_band_eq(a, b);
}

// --------------------------------------------------------------------------
// Independent former implementations.
// --------------------------------------------------------------------------

struct RefRCI {
    explicit RefRCI(int length)
        : length_(length), places_(static_cast<std::size_t>(length) + 1, 0.0) {}

    double calculate() {
        const int n = length_;
        std::vector<double> prices(buffer_.end() - n, buffer_.end());
        std::vector<int> order(n);
        for (int i = 0; i < n; ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            return prices[a] < prices[b];
        });

        std::vector<double> price_rank(n);
        double tie_loss = 0.0;
        int i = 0;
        while (i < n) {
            int j = i;
            while (j + 1 < n && prices[order[j + 1]] == prices[order[i]]) ++j;
            const double m = j - i + 1;
            tie_loss += m * (m * m - 1.0) / 12.0;
            const double average_rank = (i + j) / 2.0;
            for (int k = i; k <= j; ++k) price_rank[order[k]] = average_rank;
            i = j + 1;
        }

        double sum_d2 = 0.0;
        for (int t = 0; t < n; ++t) {
            const double d = static_cast<double>(t) - price_rank[t];
            sum_d2 += d * d;
        }
        // expectation corrected: raw -> tie-adjusted rank distance. In Spearman's correlation,
        // averaging m tied ranks removes m*(m*m-1)/12 from the sum of squared rank deviations.
        const double count = static_cast<double>(n);
        const double rank_denominator = count * (count * count - 1.0);
        const double time_ss = rank_denominator / 12.0;
        const double price_ss = time_ss - tie_loss;
        // expectation corrected: 50 -> na, because a flat window has zero price-rank variance.
        if (price_ss == 0.0) return na<double>();
        if (tie_loss > 0.0 && price_ss > 0.0) {
            const double cross = (time_ss + price_ss - sum_d2) / 2.0;
            return 100.0 * cross / std::sqrt(time_ss * price_ss);
        }
        const double rho = 1.0 - 6.0 * sum_d2 / rank_denominator;
        return rho * 100.0;
    }

    // expectation corrected: skip missing inputs -> keep the previous lap's
    // value and the last answer (recorded on TradingView).
    double compute(double src) {
        stood_ = places_[bars_++ % places_.size()];
        return answer(src);
    }

    double recompute(double src) {
        if (!bars_) return compute(src);
        places_[(bars_ - 1) % places_.size()] = stood_;
        return answer(src);
    }

    // expectation corrected: the last `length` numbers -> the places of the last
    // `length` bars. The source has length + 1 places, one for each bar in turn. A
    // bar without a number leaves in its place what an older round left there, and 0
    // before the first (docs/pages/pine-to-native.md, measured with owned scripts,
    // 2026-12-22).
    double answer(double src) {
        if (is_na(src)) return na<double>();
        places_[(bars_ - 1) % places_.size()] = src;
        const auto n = static_cast<std::size_t>(length_);
        if (bars_ < n || n < 2) return na<double>();
        buffer_.clear();
        for (std::size_t bar = bars_ - n; bar < bars_; ++bar)
            buffer_.push_back(places_[bar % places_.size()]);
        return calculate();
    }

    int length_;
    std::vector<double> places_;
    std::size_t bars_ = 0;
    double stood_ = 0.0;
    std::deque<double> buffer_;
};

struct RefMedian {
    explicit RefMedian(int length) : length_(length) {}

    double calculate() {
        std::vector<double> sorted(buffer_.begin(), buffer_.end());
        std::sort(sorted.begin(), sorted.end());
        const int n = static_cast<int>(sorted.size());
        if (n % 2 == 1) return sorted[n / 2];
        return (sorted[n / 2 - 1] + sorted[n / 2]) / 2.0;
    }

    double compute(double src) {
        before_ = buffer_;
        if (!is_na(src)) buffer_.push_back(src);
        while (static_cast<int>(buffer_.size()) > length_) buffer_.pop_front();
        if (static_cast<int>(buffer_.size()) < length_) return na<double>();
        return calculate();
    }

    double recompute(double src) {
        buffer_ = before_;
        return compute(src);
    }

    int length_;
    std::deque<double> buffer_, before_;
};

struct RefALMA {
    RefALMA(int length, double offset, double sigma, bool floor)
        : length_(length), offset_(offset), sigma_(sigma), floor_(floor) {}

    double calculate() {
        double m = offset_ * (length_ - 1);
        if (floor_) m = std::floor(m);
        double s = length_ / sigma_;
        double norm = 0.0;
        double sum = 0.0;
        for (int i = 0; i < length_; ++i) {
            const double weight =
                std::exp(-((i - m) * (i - m)) / (2.0 * s * s));
            norm += weight;
            sum += buffer_[i] * weight;
        }
        return sum / norm;
    }

    double compute(double src) {
        buffer_.push_back(src);
        if (static_cast<int>(buffer_.size()) > length_) buffer_.pop_front();
        if (static_cast<int>(buffer_.size()) < length_) return na<double>();
        return calculate();
    }

    double recompute(double src) {
        if (buffer_.empty()) return compute(src);
        buffer_.back() = src;
        if (static_cast<int>(buffer_.size()) < length_) return na<double>();
        return calculate();
    }

    int length_;
    double offset_;
    double sigma_;
    bool floor_;
    std::deque<double> buffer_;
};

struct RefMode {
    explicit RefMode(int length) : length_(length) {}

    double calculate() {
        std::unordered_map<double, int> counts;
        for (double value : buffer_) ++counts[value];
        int max_count = 0;
        double mode_value = na<double>();
        for (auto& entry : counts) {
            if (entry.second > max_count
                || (entry.second == max_count
                    && (is_na(mode_value) || entry.first < mode_value))) {
                max_count = entry.second;
                mode_value = entry.first;
            }
        }
        return mode_value;
    }

    double compute(double src) {
        before_ = buffer_;
        if (!is_na(src)) buffer_.push_back(src);
        if (static_cast<int>(buffer_.size()) > length_) buffer_.pop_front();
        if (static_cast<int>(buffer_.size()) < length_) return na<double>();
        return calculate();
    }

    double recompute(double src) {
        buffer_ = before_;
        return compute(src);
    }

    int length_;
    std::deque<double> buffer_, before_;
};

// Coverage probes use only the reference window. They do not supply expected
// outputs: those always come from the reference algorithms above.
bool median_selection_changes_zero(const RefMedian& reference, double sorted) {
    if (static_cast<int>(reference.buffer_.size()) < reference.length_
        || is_na(sorted) || sorted != 0.0) {
        return false;
    }
    std::vector<double> selected(reference.buffer_.begin(), reference.buffer_.end());
    if (std::any_of(selected.begin(), selected.end(),
                    [](double value) { return is_na(value); })) {
        return false;
    }
    const int n = static_cast<int>(selected.size());
    if (n % 2 == 1) {
        std::nth_element(selected.begin(), selected.begin() + n / 2, selected.end());
        return !exact(selected[n / 2], sorted);
    }
    std::nth_element(selected.begin(), selected.begin() + n / 2 - 1, selected.end());
    const double lower = selected[n / 2 - 1];
    std::nth_element(selected.begin(), selected.begin() + n / 2, selected.end());
    return !exact((lower + selected[n / 2]) / 2.0, sorted);
}

struct RefPercentRank {
    explicit RefPercentRank(int length) : length_(length) {}

    double compute(double src) {
        buffer_.push_back(src);
        while (static_cast<int>(buffer_.size()) > length_ + 1) buffer_.pop_front();
        if (static_cast<int>(buffer_.size()) < length_ + 1) return na<double>();

        const double current = buffer_.back();
        int count = 0;
        const int start = static_cast<int>(buffer_.size()) - 1 - length_;
        for (int i = start; i < static_cast<int>(buffer_.size()) - 1; ++i) {
            if (ref_band_lt(buffer_[i], current)
                || ref_band_eq(buffer_[i], current)) {
                ++count;
            }
        }
        // expectation corrected: count / length * 100 -> 100 * count / length (recorded on TradingView).
        return 100.0 * count / length_;
    }

    int length_;
    std::deque<double> buffer_;
};

struct RefPercentileWindow {
    explicit RefPercentileWindow(int length) : length_(length) {}

    const std::vector<double>* push(double src) {
        if (length_ < 1) return nullptr;
        before_ = ranked_;
        history_.push_back(src);
        // The outgoing rank can still set the new value's position relative
        // to a gap. Insert first, including before an equal number.
        auto at = std::find_if(ranked_.begin(), ranked_.end(),
                               [&](double held) { return held >= src; });
        // Keep the signs of adjacent equal zeros in arrival order.
        while (at != ranked_.end() && *at == src) ++at;
        ranked_.insert(at, src);
        if (static_cast<int>(history_.size()) > length_) {
            const double left = history_[history_.size() - length_ - 1];
            ranked_.erase(std::find_if(ranked_.begin(), ranked_.end(), [&](double held) {
                return std::isnan(left) ? std::isnan(held) : held == left;
            }));
        }
        return static_cast<int>(ranked_.size()) == length_ ? &ranked_ : nullptr;
    }

    const std::vector<double>* repush(double src) {
        ranked_ = before_;
        if (!history_.empty()) history_.pop_back();
        return push(src);
    }

    int length_;
    std::deque<double> history_;
    std::vector<double> ranked_, before_;
};

double ref_nearest(const std::vector<double>* ranked, double percentage) {
    if (ranked == nullptr) return na<double>();
    const int n = static_cast<int>(ranked->size());
    const double rank = std::ceil(percentage / 100.0 * n);
    if (std::isnan(rank)) return ranked->front();
    return (*ranked)[static_cast<int>(
        std::min(std::max(rank, 1.0), static_cast<double>(n))) - 1];
}

double ref_linear(const std::vector<double>* ranked, double percentage) {
    if (ranked == nullptr) return na<double>();
    const int n = static_cast<int>(ranked->size());
    // expectation corrected: percentage / 100 * n -> percentage * n / 100 (recorded on TradingView).
    const double k = std::min(std::max(percentage * n / 100.0 - 0.5, 0.0),
                              n - 1.0);
    if (std::isnan(k)) return na<double>();
    const int lower = static_cast<int>(std::floor(k));
    if (lower >= n - 1) return (*ranked)[n - 1];
    const double fraction = k - lower;
    return (*ranked)[lower] * (1.0 - fraction) + (*ranked)[lower + 1] * fraction;
}

struct RefMFI {
    explicit RefMFI(int length) : length_(length) {}

    double compute(double src, double volume) {
        saved_prev_ = prev_;
        saved_bar_count_ = bar_count_;
        saved_pos_ = pos_;
        saved_neg_ = neg_;
        ++bar_count_;

        // A missing source takes no place. Without a preceding price,
        // neither direction can exclude the flow.
        if (!is_na(src)) {
            const double flow = src * volume;
            pos_.push_back(is_na(prev_) || ref_band_gt(src, prev_) ? flow : 0.0);
            neg_.push_back(is_na(prev_) || ref_band_lt(src, prev_) ? flow : 0.0);
            if (static_cast<int>(pos_.size()) > length_) {
                pos_.pop_front();
                neg_.pop_front();
            }
        }
        prev_ = src;
        if (bar_count_ <= length_ || static_cast<int>(pos_.size()) < length_) return na<double>();

        double pos_sum = 0.0;
        double neg_sum = 0.0;
        for (double value : pos_) pos_sum += value;
        for (double value : neg_) neg_sum += value;
        // Recorded on TradingView (TA reading).
        if (neg_sum == 0.0) return 100.0;
        return 100.0 - 100.0 / (1.0 + pos_sum / neg_sum);
    }

    double recompute(double src, double volume) {
        prev_ = saved_prev_;
        bar_count_ = saved_bar_count_;
        pos_ = saved_pos_;
        neg_ = saved_neg_;
        return compute(src, volume);
    }

    int length_;
    std::deque<double> pos_;
    std::deque<double> neg_;
    double prev_ = na<double>();
    int bar_count_ = 0;
    std::deque<double> saved_pos_;
    std::deque<double> saved_neg_;
    double saved_prev_ = na<double>();
    int saved_bar_count_ = 0;
};

struct RefCMO {
    explicit RefCMO(int length) : length_(length) {}

    double compute(double src) {
        saved_prev_ = prev_;
        saved_up_ = up_;
        saved_down_ = down_;

        // The rise sum counts bars; the fall sum counts adjacent pairs.
        const double difference = src - prev_;
        up_.push_back(difference > 0.0 ? difference : 0.0);
        if (static_cast<int>(up_.size()) > length_) up_.pop_front();
        if (!std::isnan(difference)) {
            down_.push_back(std::max(-difference, 0.0));
            if (static_cast<int>(down_.size()) > length_) down_.pop_front();
        }
        prev_ = src;
        if (static_cast<int>(down_.size()) < length_) return na<double>();

        double up_sum = 0.0;
        double down_sum = 0.0;
        for (double value : up_) up_sum += value;
        for (double value : down_) down_sum += value;
        const double denominator = up_sum + down_sum;
        if (denominator == 0.0) return na<double>();
        return 100.0 * (up_sum - down_sum) / denominator;
    }

    double recompute(double src) {
        prev_ = saved_prev_;
        up_ = saved_up_;
        down_ = saved_down_;
        return compute(src);
    }

    int length_;
    std::deque<double> up_;
    std::deque<double> down_;
    double prev_ = na<double>();
    std::deque<double> saved_up_;
    std::deque<double> saved_down_;
    double saved_prev_ = na<double>();
};

// A plain list of the window's values, oldest first, and the list before the
// running bar. A bar that is played again starts from that one.
template <class Body>
struct RefWalk {
    std::size_t length;
    bool keeps_missing;
    Body body; // body(values, src), once the window is full
    std::deque<double> values, before;

    double play(double src) {
        before = values;
        if (is_na(src) && !keeps_missing) return na<double>();
        values.push_back(src);
        if (values.size() > length) values.pop_front();
        return values.size() < length ? na<double>() : body(values, src);
    }
    double compute(double src) { return play(src); }
    double recompute(double src) {
        values = before;
        return play(src);
    }
};

template <class Body>
RefWalk<Body> ref_walk(int length, bool keeps_missing, Body body) {
    return {static_cast<std::size_t>(length), keeps_missing, body, {}, {}};
}

// expectation corrected: present inputs -> last present value on each bar,
// after enough present inputs for warmup (recorded on TradingView).
struct RefWma {
    explicit RefWma(int n) : length(n) {}
    int length;
    std::vector<double> history;

    double compute(double src) {
        history.push_back(src);
        if (is_na(src)) return na<double>();
        std::deque<double> values;
        int present = 0;
        for (double x : history) {
            if (!is_na(x)) ++present;
            if (is_na(x) && values.empty()) continue;
            values.push_back(is_na(x) ? values.back() : x);
            if (static_cast<int>(values.size()) > length) values.pop_front();
        }
        return present < length ? na<double>() : weighted(values);
    }

    double recompute(double src) {
        history.pop_back();
        return compute(src);
    }
    static double weighted(const std::deque<double>& values);
};

double RefWma::weighted(const std::deque<double>& values) {
    double weighted_sum = 0.0;
    double weight_total = 0.0;
    for (std::size_t i = 0; i < values.size(); ++i) {
        const double weight = static_cast<double>(i + 1);
        weighted_sum += values[i] * weight;
        weight_total += weight;
    }
    return weighted_sum / weight_total;
}

double ref_cog(const std::deque<double>& values, double) {
    const std::size_t n = values.size();
    double num = 0.0;
    double den = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        num += values[n - 1 - i] * static_cast<double>(i + 1);
        den += values[i];
    }
    return den == 0.0 ? na<double>() : -num / den;
}

double ref_linreg(const std::deque<double>& values, double) {
    const int n = static_cast<int>(values.size());
    double sum_x = 0.0, sum_y = 0.0, sum_xy = 0.0, sum_x2 = 0.0;
    for (int i = 0; i < n; ++i) {
        const double y = values[i];
        if (is_na(y)) return na<double>();
        const double x = i;
        sum_x += x;
        sum_y += y;
        sum_xy += x * y;
        sum_x2 += x * x;
    }
    const double denom = n * sum_x2 - sum_x * sum_x;
    // expectation corrected: source -> na, because one point does not
    // determine a slope (recorded on TradingView).
    if (denom == 0.0) return na<double>();
    const double slope = (n * sum_xy - sum_x * sum_y) / denom;
    const double intercept = (sum_y - slope * sum_x) / n;
    return intercept + slope * (n - 1 - kLinregOffset);
}

// Keep the whole sequence so a gap can bring older values into a window.
struct RefHistory {
    int length;
    double (*evaluate)(const std::vector<double>&, int);
    std::vector<double> calls{};

    double compute(double src) {
        calls.push_back(src);
        return evaluate(calls, length);
    }
    double recompute(double src) {
        calls.back() = src;
        return evaluate(calls, length);
    }
};

// The second source of a correlation, made from the first.
double partner(double src) { return is_na(src) ? src : src * src / 7.0 - src; }

double ref_correlation(const std::vector<double>& values, int n) {
    // Both sources are missing together here. Find the last n complete
    // pairs, then add them oldest first to keep the order of rounding.
    auto start = values.end();
    int found = 0;
    while (start != values.begin() && found < n)
        if (!is_na(*--start)) ++found;
    if (found < n) return na<double>();
    double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
    for (auto it = start; it != values.end(); ++it) {
        if (is_na(*it)) continue;
        const double x = *it, y = partner(x);
        sx += x;
        sy += y;
        sxx += x * x;
        syy += y * y;
        sxy += x * y;
    }
    const double den = std::sqrt((n * sxx - sx * sx) * (n * syy - sy * sy));
    if (den == 0) return 0.0;
    return (n * sxy - sx * sy) / den;
}

double ref_mean_deviation(const std::deque<double>& values, double) {
    double sum = 0.0;
    for (double value : values) sum += value;
    const double mean = sum / static_cast<double>(values.size());
    double deviations = 0.0;
    for (double value : values) deviations += std::abs(value - mean);
    return deviations / static_cast<double>(values.size());
}

template <bool High>
double ref_pivot(const std::vector<double>& values, int side) {
    const int length = 2 * side + 1;
    const int bars = static_cast<int>(values.size());
    if (bars < length) return na<double>();
    // Newest first, so an older tie cannot win. A missing source takes
    // one bar of distance but none of the available places.
    int winner = -1, present = 0;
    for (int i = bars - 1; i >= 0 && present < length; --i) {
        if (is_na(values[i])) continue;
        ++present;
        if (winner < 0 || (High ? values[i] > values[winner] : values[i] < values[winner]))
            winner = i;
    }
    return winner == bars - 1 - side ? values[winner] : na<double>();
}

// --------------------------------------------------------------------------
// Differential rows.
// --------------------------------------------------------------------------

// Values whose sums round, equal ones and zeros of both signs. Missing ones
// stand in the first third only, so that every window is once free of them.
std::vector<double> rounding_series(int count) {
    std::vector<double> series;
    const auto small = seeded_series();
    std::uint32_t state = 0x2545f491u;
    for (int i = 0; i < count; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        double value = (static_cast<double>(state >> 8) - 8388608.0) / 3e4;
        if (state % 4 == 0) value = small[i % kSeededBars];
        if (is_na(value) && i > count / 3) value = 0.5;
        series.push_back(value);
    }
    return series;
}

// Both take the same bars. Most bars are played again, up to three times and
// each time with another value; a missing one may stand first, last or between.
template <class Actual, class Reference>
void check_played_again(const char* name, int length, Actual actual, Reference reference,
                        bool expect_numbers = true) {
    const int bars = 3 * length + 60;
    const auto series = rounding_series(4 * bars);
    int numbers = 0;
    for (int bar = 0; bar < bars; ++bar) {
        for (int again = 0; again <= bar % 4; ++again) {
            const double src = series[4 * bar + again];
            const double expected = again ? reference.recompute(src) : reference.compute(src);
            check_value(again ? actual.recompute(src) : actual.compute(src), expected,
                        name, length, bar);
            if (!is_na(expected)) ++numbers;
        }
    }
    check_true(expect_numbers ? numbers > 0 : numbers == 0, name);
}

// An indicator with one source, whatever its own arguments and result are.
template <class Object, class Call>
struct OneSource {
    Object object;
    Call call;
    double compute(double src) { return call(object, src, false); }
    double recompute(double src) { return call(object, src, true); }
};
template <class Object, class Call>
OneSource<Object, Call> one_source(Object object, Call call) { return {object, call}; }

void test_walks() {
    for (int length : {1, 2, 5, 21, 50, 333}) {
        check_played_again("WMA replayed", length, ta::WMA(length), RefWma(length));
        check_played_again("COG replayed", length, ta::COG(length),
                           ref_walk(length, true, ref_cog));
        check_played_again("Linreg replayed", length,
            one_source(ta::Linreg(length), [](ta::Linreg& f, double src, bool again) {
                return again ? f.recompute(src, kLinregOffset) : f.compute(src, kLinregOffset);
            }), ref_walk(length, true, ref_linreg), length != 1);
        check_played_again("Correlation replayed", length,
            one_source(ta::Correlation(length), [](ta::Correlation& f, double src, bool again) {
                return again ? f.recompute(src, partner(src)) : f.compute(src, partner(src));
            }), RefHistory{length, ref_correlation});
        // expectation corrected: skip missing bars -> missing deviation
        // until they leave the window (recorded on TradingView).
        check_played_again("CCI deviation replayed", length,
            one_source(ta::CCI(length), [](ta::CCI& f, double src, bool again) {
                again ? f.recompute(src) : f.compute(src);
                return f.mean_deviation();
            }), ref_walk(length, true, ref_mean_deviation));
        check_played_again("Median replayed", length, ta::Median(length), RefMedian(length));
        check_played_again("ALMA replayed", length, ta::ALMA(length, 0.73, 5.0, false),
                           RefALMA(length, 0.73, 5.0, false));
        check_played_again("PercentRank replayed", length, ta::PercentRank(length),
            ref_walk(length + 1, true, [](const std::deque<double>& values, double src) {
                int count = 0;
                for (std::size_t i = 0; i + 1 < values.size(); ++i)
                    count += values[i] <= src || ref_band_eq(values[i], src);
                // expectation corrected: count / length * 100 -> 100 * count / length (recorded on TradingView).
                return 100.0 * count / static_cast<double>(values.size() - 1);
            }));
        check_played_again("CMO replayed", length, ta::CMO(length), RefCMO(length));
        check_played_again("MFI replayed", length,
            one_source(ta::MFI(length), [](ta::MFI& f, double src, bool again) {
                return again ? f.recompute(src, partner(src)) : f.compute(src, partner(src));
            }),
            one_source(RefMFI(length), [](RefMFI& f, double src, bool again) {
                return again ? f.recompute(src, partner(src)) : f.compute(src, partner(src));
            }));
    }
    for (int side : {1, 2, 7}) {
        check_played_again("PivotHigh replayed", side, ta::PivotHigh(side, side),
                           RefHistory{side, ref_pivot<true>});
        check_played_again("PivotLow replayed", side, ta::PivotLow(side, side),
                           RefHistory{side, ref_pivot<false>});
    }
}

// The bands keep one sum of the source; before, ta.sma kept a second one.
void test_bands_middle() {
    for (int length : {1, 5, 21, 333}) {
        ta::BB bands(length, 2.5);
        ta::SMA average(length);
        ta::StdDev deviation(length);
        const auto series = rounding_series(4 * (3 * length + 60));
        for (int bar = 0; bar < 3 * length + 60; ++bar) {
            for (int again = 0; again <= bar % 4; ++again) {
                const double src = series[4 * bar + again];
                const auto actual = again ? bands.recompute(src) : bands.compute(src);
                const double middle = again ? average.recompute(src) : average.compute(src);
                const double sd = again ? deviation.recompute(src) : deviation.compute(src);
                check_value(actual.middle, middle, "BB middle", length, bar);
                check_value(actual.upper, middle + 2.5 * sd, "BB upper", length, bar);
                check_value(actual.lower, middle - 2.5 * sd, "BB lower", length, bar);
            }
        }
    }
}

// ta.ema as it was: every bar asked for the seed and counted the ready inputs.
struct RefEMA {
    int length;
    bool simple;
    double value = na<double>(), sum = 0.0;
    int count = 0, ready = 0;

    bool complete() const { return count > 0 && (!simple || count >= length) && ready >= length; }
    double step(double src, bool counted) {
        if (is_na(src)) return na<double>();
        if (counted && ready < length) ++ready;
        if (count > 0 && (!simple || count >= length)) {
            value = value + 2.0 / (static_cast<double>(length) + 1.0) * (src - value);
        } else if (!simple) {
            value = src;
        } else {
            sum += src;
            if (count + 1 == length) value = sum / length;
        }
        ++count;
        return value;
    }
};

// Once both are complete the average only takes its step: played again, over
// missing values, and after a copy of an earlier state was put back.
void test_settled_average() {
    for (int length : {1, 2, 5, 50}) {
        for (bool simple : {false, true}) {
            ta::EMA actual(length, simple ? ta::EmaSeeding::SimpleAverage
                                          : ta::EmaSeeding::FirstValue);
            RefEMA held{length, simple}, before = held;
            const int bars = 4 * length + 60;
            const auto series = rounding_series(4 * bars);
            for (int bar = 0; bar < bars; ++bar) {
                if (bar % 7 == 3) {
                    const ta::EMA kept = actual;
                    actual.compute(1e6);
                    actual = kept;
                }
                for (int again = 0; again <= bar % 4; ++again) {
                    // So few digits that the plain sum of a seed is exact.
                    const double src = std::round(series[4 * bar + again] * 64.0) / 64.0;
                    const bool counted = (bar + again) % 3 != 0;
                    if (again) held = before;
                    before = held;
                    const double got = again ? actual.recompute(src, counted)
                                             : actual.compute(src, counted);
                    check_value(got, held.step(src, counted), "EMA replayed", length, bar);
                    check_true(actual.ready() == (held.ready >= length), "EMA ready");
                    check_true(actual.settled() == before.complete(), "EMA settled");
                }
            }
            check_true(actual.settled(), "EMA settled in the end");
        }
    }
}

// Newest first, as many as may be asked for; a missing value is kept too.
void test_value_when() {
    for (int greatest : {0, 1, 4}) {
        ta::ValueWhen actual(greatest);
        std::deque<double> held, before;
        const std::size_t kept = greatest < 1 ? 1 : greatest + 1;
        const auto series = rounding_series(4 * 400);
        for (int bar = 0; bar < 400; ++bar) {
            for (int again = 0; again <= bar % 4; ++again) {
                const double src = series[4 * bar + again];
                const bool on = (bar * 7 + again * 3) % 5 < 2;
                const int asked = (bar + again) % (greatest + 2);
                if (again) held = before;
                before = held;
                if (on) {
                    held.push_front(src);
                    if (held.size() > kept) held.pop_back();
                }
                const double expected = asked < static_cast<int>(held.size()) ? held[asked] : na<double>();
                check_value(again ? actual.recompute(on, src, asked) : actual.compute(on, src, asked),
                            expected, "ValueWhen replayed", greatest, bar);
            }
        }
    }
}

// The median sorts its window once, when it is first full, however long it is.
void test_median_sorts() {
    for (int length : {14, 500}) {
        ta::Median median(length);
        for (int bar = 0; bar < 3000; ++bar) {
            median.compute(1.0 + (bar * 7919) % 1009);
            if (bar % 3 == 0) median.recompute(1.0 + (bar * 104729) % 1013);
        }
        check_true(median.sorts() == 1, "Median sorts once");
    }
}

// Positions come one after the other, jump ahead, come back and may be
// negative; the slot is always the position modulo the size.
void test_ring_lap() {
    std::uint32_t state = 0x9e3779b9u;
    for (long long size : {1, 2, 7, 1024}) {
        detail::RingLap lap;
        long long position = -3 * size;
        for (int step = 0; step < 20000; ++step) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            position += state % 16 ? 1 : static_cast<long long>(state >> 8) % (4 * size) - size;
            const auto slot = lap.slot(position, static_cast<std::size_t>(size));
            const auto expected = ((position % size) + size) % size;
            check_true(static_cast<long long>(slot) == expected, "ring lap slot");
        }
    }
}

void test_rci() {
    for (int length : kLengths) {
        ta::RCI actual(length);
        RefRCI reference(length);
        int compared = 0;
        for (int bar = 0; bar < static_cast<int>(kSeries.size()); ++bar) {
            check_value(actual.compute(kSeries[bar]), reference.compute(kSeries[bar]),
                        "RCI", length, bar);
            ++compared;
        }
        check_count(compared, static_cast<int>(kSeries.size()), "RCI", length);
    }
}

void test_median() {
    ta::Median signed_median(5);
    std::array<double, 5> values{1.0, -0.0, 0.0, -0.0, 1.0};
    double middle = 0;
    for (double x : values) middle = signed_median.compute(x);
    std::sort(values.begin(), values.end());
    check_value(middle, values[2], "middle order statistic", 5, 4);
    for (int length : kLengths) {
        ta::Median actual(length);
        RefMedian reference(length);
        int compared = 0;
        for (int bar = 0; bar < static_cast<int>(kSeries.size()); ++bar) {
            check_value(actual.compute(kSeries[bar]), reference.compute(kSeries[bar]),
                        "Median", length, bar);
            ++compared;
        }
        check_count(compared, static_cast<int>(kSeries.size()), "Median", length);
    }
}

void test_alma() {
    for (int length : kLengths) {
        for (bool floor : {false, true}) {
            ta::ALMA actual(length, 0.73, 5.0, floor);
            RefALMA reference(length, 0.73, 5.0, floor);
            int compared = 0;
            for (int bar = 0; bar < static_cast<int>(kSeries.size()); ++bar) {
                check_value(actual.compute(kSeries[bar]), reference.compute(kSeries[bar]),
                            floor ? "ALMA floor" : "ALMA", length, bar);
                ++compared;
            }
            check_count(compared, static_cast<int>(kSeries.size()),
                        floor ? "ALMA floor" : "ALMA", length);
        }
    }
}

void test_mode() {
    ta::Mode winner(2);
    winner.compute(0.0);
    winner.compute(-0.0);
    std::unordered_map<double, int> retained;
    for (double x : {-0.0, -0.0}) ++retained[x];
    check_value(winner.compute(-0.0), retained.begin()->first, "retained key", 2, 2);
    std::unordered_map<double, int> mixed;
    for (double x : {-0.0, 0.0}) ++mixed[x];
    check_value(winner.compute(0.0), mixed.begin()->first, "first equal key", 2, 3);
    for (int length : kLengths) {
        ta::Mode actual(length);
        RefMode reference(length);
        int compared = 0;
        for (int bar = 0; bar < static_cast<int>(kSeries.size()); ++bar) {
            check_value(actual.compute(kSeries[bar]), reference.compute(kSeries[bar]),
                        "Mode", length, bar);
            ++compared;
        }
        check_count(compared, static_cast<int>(kSeries.size()), "Mode", length);
    }
}

void test_median_seeded() {
    const auto series = seeded_series();
    int selection_witnesses = 0;
    for (int length = 3; length <= 21; ++length) {
        ta::Median actual(length);
        RefMedian reference(length);
        int compared = 0;
        int negative_zeros = 0;
        int positive_zeros = 0;
        for (int bar = 0; bar < kSeededBars; ++bar) {
            const double expected = reference.compute(series[bar]);
            check_value(actual.compute(series[bar]), expected,
                        "Median seeded signed zero", length, bar);
            ++compared;
            if (!is_na(expected) && expected == 0.0) {
                if (std::signbit(expected)) ++negative_zeros;
                else ++positive_zeros;
            }
            if (!is_na(series[bar]) && median_selection_changes_zero(reference, expected)) {
                ++selection_witnesses;
            }
        }
        check_count(compared, kSeededBars, "Median seeded signed zero", length);
        check_true(negative_zeros > 0 && positive_zeros > 0,
                   "Median seeded reference produces both zero signs");
    }
    check_true(selection_witnesses > 0,
               "Median seeded compares zeros reordered by unguarded selection");
}

void test_mode_seeded() {
    const auto series = seeded_series();
    for (int length = 3; length <= 21; ++length) {
        ta::Mode actual(length);
        RefMode reference(length);
        int compared = 0;
        int negative_zeros = 0;
        int positive_zeros = 0;
        for (int bar = 0; bar < kSeededBars; ++bar) {
            const double expected = reference.compute(series[bar]);
            check_value(actual.compute(series[bar]), expected,
                        "Mode seeded zero winner", length, bar);
            ++compared;
            if (!is_na(expected) && expected == 0.0) {
                if (std::signbit(expected)) ++negative_zeros;
                else ++positive_zeros;
            }
        }
        check_count(compared, kSeededBars, "Mode seeded zero winner", length);
        check_true(negative_zeros > 0 && positive_zeros > 0,
                   "Mode seeded reference produces both zero signs");
    }
}

void test_mode_seeded_withdrawn_values() {
    const auto series = seeded_series();
    int changed_winners = 0;
    for (int length = 3; length <= 21; ++length) {
        ta::Mode actual(length);
        RefMode committed(length), provisional(length);
        int compared = 0;
        int withdrawn = 0;
        int following = 0;
        int ready = 0;
        for (int bar = 0; bar < kSeededBars; ++bar) {
            const double src = series[bar];
            if (is_na(src)) {
                provisional = committed;
                check_value(actual.compute(1.0), provisional.compute(1.0),
                            "Mode provisional bar", length, bar);
                check_value(actual.recompute(src), committed.compute(src),
                            "Mode withdrawn bar", length, bar);
                ++withdrawn;
            } else {
                const double expected = committed.compute(src);
                check_value(actual.compute(src), expected, "Mode final window", length, bar);
                if (!is_na(expected)) ++ready;
                if (bar > 0 && is_na(series[bar - 1])) {
                    if (!exact(expected, provisional.compute(src))) ++changed_winners;
                    ++following;
                }
            }
            ++compared;
        }
        check_count(compared, kSeededBars, "Mode final bars", length);
        check_count(withdrawn, kSeededBars / kGapPeriod, "Mode withdrawals", length);
        check_count(following, (kSeededBars - 1) / kGapPeriod, "Mode bars after withdrawal", length);
        // expectation corrected: bars-length+1 -> valid bars-length+1, because na takes no slot.
        check_count(ready, kSeededBars - kSeededBars / kGapPeriod - length + 1,
                    "Mode final ready windows", length);
    }
    check_true(changed_winners > 0, "retaining a withdrawn value changes the next mode");
}

void test_alma_cached_weights() {
    std::fenv_t saved_environment{};
    const int saved = std::fegetenv(&saved_environment);
    check_true(saved == 0, "ALMA cache witness can save floating environment");
    if (saved != 0) return;

    for (bool floor : {false, true}) {
        // W=5, offset=0.5, sigma=100 gives exponents -800, -200, 0, -200,
        // -800. The tails underflow to zero; the other cached weights and
        // their sums/products with 1.0 are normal or exactly zero.
        // A volatile parameter keeps the reference exp calls observable.
        volatile double sigma = 100.0;
        ta::ALMA actual(5, 0.5, sigma, floor);
        RefALMA reference(5, 0.5, sigma, floor);
        for (int bar = 0; bar < 5; ++bar) {
            actual.compute(1.0);
            reference.compute(1.0);
        }
        int compared = 0;
        for (int again = 0; again < 2; ++again) {
            check_true(std::feclearexcept(FE_ALL_EXCEPT) == 0,
                       "ALMA cache witness can clear reference flags");
            const double expected = again == 0
                ? reference.compute(1.0) : reference.recompute(1.0);
            const bool reference_underflow = std::fetestexcept(FE_UNDERFLOW) != 0;
            check_true(reference_underflow,
                       "ALMA former per-call exp raises underflow (positive control)");
            check_true(std::feclearexcept(FE_ALL_EXCEPT) == 0,
                       "ALMA cache witness can clear production flags");
            const double value = again == 0
                ? actual.compute(1.0) : actual.recompute(1.0);
            const bool actual_underflow = std::fetestexcept(FE_UNDERFLOW) != 0;
            check_value(value, expected, "ALMA cached weights value", 5, again);
            check_true(!actual_underflow, again == 0
                ? "ALMA cached weights compute does not repeat exp underflow"
                : "ALMA cached weights recompute does not repeat exp underflow");
            ++compared;
        }
        check_count(compared, 2, "ALMA cached weights", 5);
    }
    check_true(std::fesetenv(&saved_environment) == 0,
               "ALMA cache witness restores floating environment");
}

void test_percent_rank() {
    for (int length : kLengths) {
        ta::PercentRank actual(length);
        RefPercentRank reference(length);
        int compared = 0;
        for (int bar = 0; bar < static_cast<int>(kSeries.size()); ++bar) {
            check_value(actual.compute(kSeries[bar]), reference.compute(kSeries[bar]),
                        "PercentRank", length, bar);
            ++compared;
        }
        check_count(compared, static_cast<int>(kSeries.size()), "PercentRank", length);
    }
}

void test_percentiles() {
    constexpr std::array<double, 18> kPercentages = {
        0.0, 25.0, 50.0, 75.0, 100.0, 50.0, 25.0, 75.0, 50.0,
        0.0, 100.0, 50.0, 25.0, 75.0, 50.0, 100.0, 0.0, 50.0,
    };
    for (int length : kLengths) {
        ta::PercentileNearestRank nearest(length);
        ta::PercentileLinearInterpolation linear(length);
        RefPercentileWindow nearest_reference(length);
        RefPercentileWindow linear_reference(length);
        int compared_nearest = 0;
        int compared_linear = 0;
        for (int bar = 0; bar < static_cast<int>(kSeries.size()); ++bar) {
            check_value(nearest.compute(kSeries[bar], kPercentages[bar]),
                        ref_nearest(nearest_reference.push(kSeries[bar]),
                                    kPercentages[bar]),
                        "PercentileNearestRank", length, bar);
            check_value(linear.compute(kSeries[bar], kPercentages[bar]),
                        ref_linear(linear_reference.push(kSeries[bar]),
                                   kPercentages[bar]),
                        "PercentileLinearInterpolation", length, bar);
            ++compared_nearest;
            ++compared_linear;
        }
        check_count(compared_nearest, static_cast<int>(kSeries.size()),
                    "PercentileNearestRank", length);
        check_count(compared_linear, static_cast<int>(kSeries.size()),
                    "PercentileLinearInterpolation", length);
    }

    // Without gaps the old order was a stable sort of the current inputs.
    // Repeated values include both zero signs, so compare the actual bits.
    const double tied[] = {3, -0.0, 0.0, 3, 2, -0.0, 2, 2, 0.0, 1, 1};
    for (double percentage : {0.0, 25.0, 50.0, 75.0, 100.0}) {
        ta::PercentileNearestRank rank(4);
        ta::PercentileLinearInterpolation linear(4);
        std::vector<double> window;
        int bar = 0;
        for (double x : tied) {
            window.push_back(x);
            if (window.size() > 4) window.erase(window.begin());
            auto sorted = window;
            std::stable_sort(sorted.begin(), sorted.end());
            const auto* full = sorted.size() == 4 ? &sorted : nullptr;
            check_value(rank.compute(x, percentage), ref_nearest(full, percentage),
                        "nearest tied ranks", 4, bar);
            check_value(linear.compute(x, percentage), ref_linear(full, percentage),
                        "linear tied ranks", 4, bar);
            ++bar;
        }
    }
}

void test_percentile_infinity_eviction() {
    constexpr double inf = std::numeric_limits<double>::infinity();
    ta::PercentileNearestRank nearest(2);
    ta::PercentileLinearInterpolation linear(2);
    for (double sample : {inf, -inf}) {
        nearest.compute(sample, 100.0);
        linear.compute(sample, 100.0);
    }
    // In a window of two, 5 evicts the oldest (+inf), leaving [-inf, 5].
    // At 100%, ceil(1 * 2) - 1 = 1 and min(1 * 2 - 0.5, 1) = 1: both read 5.
    const double rank = nearest.compute(5.0, 100.0);
    const double interpolated = linear.compute(5.0, 100.0);
    check_true(rank == 5.0 && interpolated == 5.0,
               "both percentiles must return 5 after evicting +inf before -inf");
}

void test_percentile_gap_order() {
    // [5,na,7] takes 4 before 5, then loses 5: [4,na,7]. Removing
    // 5 first would place 4 after the gap. The second sequence puts
    // equal values on opposite sides of a gap under the old ordering.
    for (std::size_t pages : {0u, 8u}) {
        WindowCacheScope scope({pages});
        ta::PercentileWindow actual(3);
        RefPercentileWindow reference(3);
        const auto check = [&](double x, bool again, int bar) {
            auto view = again ? actual.repush_paged(x) : actual.push_paged(x);
            const auto* expected = again ? reference.repush(x) : reference.push(x);
            check_value(view.nearest_rank(na<double>()), ref_nearest(expected, na<double>()),
                        "missing percentage", 3, bar);
            for (double pct : {0.0, 50.0, 100.0}) {
                check_value(view.nearest_rank(pct), ref_nearest(expected, pct),
                            "nearest rank across a gap", 3, bar);
                check_value(view.linear_interpolation(pct), ref_linear(expected, pct),
                            "linear rank across a gap", 3, bar);
            }
        };
        int bar = 0;
        for (double x : {5.0, na<double>(), 7.0, 4.0, 4.0, na<double>(), 4.0, 4.0, 8.0}) {
            check(x, false, bar);
            check(is_na(x) ? 3.0 : na<double>(), true, bar);
            check(x, true, bar);
            ++bar;
        }
    }
}

void test_mfi_cmo() {
    for (int length : kLengths) {
        ta::MFI actual_mfi(length);
        RefMFI reference_mfi(length);
        ta::CMO actual_cmo(length);
        RefCMO reference_cmo(length);
        int compared_mfi = 0;
        int compared_cmo = 0;
        for (int bar = 0; bar < static_cast<int>(kSeries.size()); ++bar) {
            const double src = kSeries[bar];
            const double volume = volume_at(bar);
            check_value(actual_mfi.compute(src, volume),
                        reference_mfi.compute(src, volume), "MFI", length, bar);
            check_value(actual_cmo.compute(src), reference_cmo.compute(src),
                        "CMO", length, bar);
            ++compared_mfi;
            ++compared_cmo;
        }
        check_count(compared_mfi, static_cast<int>(kSeries.size()), "MFI", length);
        check_count(compared_cmo, static_cast<int>(kSeries.size()), "CMO", length);
    }
}

void test_recompute_paths() {
    const std::array<double, 8> finite = {3.0, 1.0, 1.0, 2.0, 5.0, 2.0, 4.0, 1.0};

    ta::RCI rci(5);
    RefRCI rci_reference(5);
    ta::Median median(5);
    RefMedian median_reference(5);
    ta::ALMA alma(5, 0.73, 5.0, true);
    RefALMA alma_reference(5, 0.73, 5.0, true);
    ta::Mode mode(5);
    RefMode mode_reference(5);
    RefMode mode_before_last(5);
    int compared = 0;
    for (int bar = 0; bar < static_cast<int>(finite.size()); ++bar) {
        check_value(rci.compute(finite[bar]), rci_reference.compute(finite[bar]),
                    "RCI recompute setup", 5, bar);
        check_value(median.compute(finite[bar]), median_reference.compute(finite[bar]),
                    "Median recompute setup", 5, bar);
        check_value(alma.compute(finite[bar]), alma_reference.compute(finite[bar]),
                    "ALMA recompute setup", 5, bar);
        if (bar + 1 == static_cast<int>(finite.size())) mode_before_last = mode_reference;
        check_value(mode.compute(finite[bar]), mode_reference.compute(finite[bar]),
                    "Mode recompute setup", 5, bar);
        ++compared;
    }
    check_value(rci.recompute(9.25), rci_reference.recompute(9.25),
                "RCI recompute", 5, 8);
    // A missing replacement restores the previous lap's slot. The next
    // number ranks against it (recorded on TradingView).
    check_value(rci.recompute(na<double>()), rci_reference.recompute(na<double>()),
                "RCI missing replacement", 5, 7);
    check_value(rci.compute(3.5), rci_reference.compute(3.5),
                "RCI after missing replacement", 5, 8);
    check_value(median.recompute(9.25), median_reference.recompute(9.25),
                "Median recompute", 5, 8);
    check_value(alma.recompute(9.25), alma_reference.recompute(9.25),
                "ALMA recompute", 5, 8);
    check_value(mode.recompute(9.25), mode_reference.recompute(9.25),
                "Mode recompute", 5, 8);
    check_value(mode.recompute(na<double>()), mode_before_last.compute(na<double>()),
                "Mode recompute NA", 5, 9);
    check_value(mode.compute(8.5), mode_before_last.compute(8.5),
                "Mode after recompute NA", 5, 10);
    compared += 2;
    ++compared;
    check_true(compared == static_cast<int>(finite.size()) + 3,
               "recompute differential count");

    ta::MFI mfi(5);
    RefMFI mfi_reference(5);
    ta::CMO cmo(5);
    RefCMO cmo_reference(5);
    for (int bar = 0; bar < static_cast<int>(finite.size()); ++bar) {
        check_value(mfi.compute(finite[bar], 100.0 + bar),
                    mfi_reference.compute(finite[bar], 100.0 + bar),
                    "MFI recompute setup", 5, bar);
        check_value(cmo.compute(finite[bar]), cmo_reference.compute(finite[bar]),
                    "CMO recompute setup", 5, bar);
    }
    check_value(mfi.recompute(9.25, 143.0),
                mfi_reference.recompute(9.25, 143.0), "MFI recompute", 5, 8);
    check_value(cmo.recompute(9.25), cmo_reference.recompute(9.25),
                "CMO recompute", 5, 8);
}

// --------------------------------------------------------------------------
// Allocation witness. These windows still use std::deque<double>: warmed
// compute calls can allocate a node as the ends move. Count that separately
// from temporary vector/map/node allocations, over 384 calls at W=5 and W=50.
// libstdc++ nodes are 512 bytes (64 doubles); libc++ nodes are 4096 bytes
// (512 doubles). Both obey the conservative ceil(calls/64)+1 node bound here.
// At these lengths the former vectors (4W/8W bytes) cannot masquerade as a
// deque node. All measured inputs are finite. Only the indicator and the
// nonallocating size callback run inside the measured span.
// --------------------------------------------------------------------------

#if defined(_LIBCPP_VERSION)
constexpr std::size_t kDequeNodeBytes = 4096;
#else
constexpr std::size_t kDequeNodeBytes = 512;
#endif
// Warm through four node widths, including libc++'s initial pointer-map
// growth, so the measured allocations are steady-state node turnover.
constexpr int kAllocationWarmup = 4 * kDequeNodeBytes / sizeof(double);
constexpr int kAllocationCalls = 384;
constexpr std::size_t kDequeNodeBound = (kAllocationCalls + 63) / 64 + 1;

struct AllocationCounts {
    std::size_t deque_nodes = 0;
    std::size_t other = 0;
    int calls = 0;
};

AllocationCounts* active_allocation_counts = nullptr;

void count_window_allocation(std::size_t size) {
    if (size == kDequeNodeBytes) ++active_allocation_counts->deque_nodes;
    else ++active_allocation_counts->other;
}

template <class Indicator>
AllocationCounts allocations_after_warmup(int length) {
    Indicator indicator(length);
    volatile double sink = 0.0;
    for (int i = 0; i < kAllocationWarmup; ++i) sink = indicator.compute(1.25 + i);
    AllocationCounts counts;
    active_allocation_counts = &counts;
    global_allocation::on_recorded = count_window_allocation;
    global_allocation::recording = true;
    for (int i = 0; i < kAllocationCalls; ++i) {
        sink = indicator.compute(1000.0 + i);
        ++counts.calls;
    }
    global_allocation::recording = false;
    global_allocation::on_recorded = nullptr;
    active_allocation_counts = nullptr;
    (void)sink;
    return counts;
}

template <class Indicator, class Reference>
void check_window_allocations(const char* name, int length) {
    const auto counts = allocations_after_warmup<Indicator>(length);
    char label[160];
    std::snprintf(label, sizeof(label), "%s allocation span", name);
    check_count(counts.calls, kAllocationCalls, label, length);
    std::snprintf(label, sizeof(label),
                  "%s length=%d temporary allocations=%zu expected=0",
                  name, length, counts.other);
    check_true(counts.other == 0, label);
    std::snprintf(label, sizeof(label),
                  "%s length=%d deque node allocations=%zu bound=%zu",
                  name, length, counts.deque_nodes, kDequeNodeBound);
    check_true(counts.deque_nodes <= kDequeNodeBound, label);

    // Positive control: the same measurement must see at least one temporary
    // allocation on EVERY former-algorithm call, not just a deque boundary.
    const auto old_counts = allocations_after_warmup<Reference>(length);
    std::snprintf(label, sizeof(label), "%s former allocation span", name);
    check_count(old_counts.calls, kAllocationCalls, label, length);
    std::snprintf(label, sizeof(label),
                  "%s length=%d former temporary allocations=%zu minimum=%d",
                  name, length, old_counts.other, kAllocationCalls);
    check_true(old_counts.other >= static_cast<std::size_t>(kAllocationCalls), label);
}

void test_allocations() {
    for (int length : {5, 50}) {
        check_window_allocations<ta::RCI, RefRCI>("RCI", length);
        check_window_allocations<ta::Median, RefMedian>("Median", length);
        check_window_allocations<ta::Mode, RefMode>("Mode", length);
    }
}

}  // namespace

int main() {
    test_rci();
    test_median();
    test_alma();
    test_mode();
    test_median_seeded();
    test_mode_seeded();
    test_mode_seeded_withdrawn_values();
    test_alma_cached_weights();
    test_percent_rank();
    test_percentiles();
    test_percentile_gap_order();
    test_percentile_infinity_eviction();
    test_mfi_cmo();
    test_recompute_paths();
    test_walks();
    test_bands_middle();
    test_settled_average();
    test_value_when();
    test_median_sorts();
    test_ring_lap();
    test_allocations();

    std::printf("test_ta_window_optimizations: checks=%d failures=%d\n",
                checks, failures);
    return failures == 0 ? 0 : 1;
}
