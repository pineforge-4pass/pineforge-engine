// The series-length statistics classes of
// <pineforge/source/pine_ta_series_stats.hpp>: ta.stdev, ta.variance, ta.dev,
// ta.range, ta.median, ta.mode, ta.percentrank,
// ta.percentile_linear_interpolation, ta.correlation and math.sum with a
// length taken on each call.
//
// For each class, on an invented tape with na bars:
//   1. a constant length agrees with the fixed class except for range
//      windows with missing inputs, through compute() and recompute();
//   2. a length that changes on every call gives the function computed
//      directly over the window the class documents;
//   3. recompute() gives what compute() gives from the state the call found;
//   4. an invalid length stops the run with SeriesSma's text.
// The first three also run under a lookback cap, where a site keeps a
// bounded ring of its inputs.
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/detail/ta_lookback.hpp>
#include <pineforge/math.hpp>
#include <pineforge/na.hpp>
#include <pineforge/owned_storage.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {

namespace pf = pineforge;

constexpr int kBars = 48;

// One bar of the invented tape: two sources and a percentage.
struct Row {
    double a;
    double b;
    double pct;
};

double missing() { return pf::na<double>(); }
bool is_missing(double value) { return pf::is_na(value); }

// Every value is a small multiple of 0.25, so window sums are exact.
Row tape(int bar) {
    Row row;
    row.a = 12.0 + 0.25 * static_cast<double>((bar * 7 + bar / 3) % 5);
    row.b = 3.0 + 0.5 * static_cast<double>((bar * 3 + bar / 5) % 7);
    row.pct = 10.0 + static_cast<double>((bar * 13) % 80);
    if (bar == 9 || bar == 21 || bar == 30) row.a = missing();
    if (bar == 14) row.b = missing();
    return row;
}

Row tape_without_na(int bar) {
    Row row = tape(bar);
    if (is_missing(row.a)) row.a = 11.5;
    if (is_missing(row.b)) row.b = 2.5;
    return row;
}

// What a bar carries before its final values: other numbers, na on some bars.
Row provisional(int bar) {
    Row row;
    row.a = bar % 8 == 2 ? missing() : 14.5 - 0.25 * static_cast<double>(bar % 6);
    row.b = 6.0 - 0.5 * static_cast<double>(bar % 5);
    row.pct = 90.0 - static_cast<double>(bar % 7);
    return row;
}

// 1, 2 or 3 on even bars and 4 or 5 on odd bars: no two calls in a row share
// a length.
int changing_length(int bar) {
    return bar % 2 == 0 ? 1 + (bar / 2) % 3 : 4 + (bar / 2) % 2;
}

// Another length in 1..5.
int other_length(int length) { return length % 5 + 1; }

std::uint64_t bits(double value) {
    std::uint64_t result;
    std::memcpy(&result, &value, sizeof result);
    return result;
}

[[noreturn]] void fail(const char* subject, const char* check, int bar, double length,
                       double actual, double expected) {
    std::fprintf(stderr, "FAIL: %s: %s at bar %d, length %g: got %.17g, expected %.17g\n",
                 subject, check, bar, length, actual, expected);
    std::exit(1);
}

void require_same(const char* subject, const char* check, int bar, double length,
                  double actual, double expected) {
    const bool same = is_missing(expected)
        ? is_missing(actual)
        : (!is_missing(actual) && bits(actual) == bits(expected));
    if (!same) fail(subject, check, bar, length, actual, expected);
}

void require_close(const char* subject, const char* check, int bar, double length,
                   double actual, double expected) {
    bool matches;
    if (is_missing(actual) || is_missing(expected)) {
        matches = is_missing(actual) && is_missing(expected);
    } else {
        matches = std::fabs(actual - expected) <= 1e-9 * std::max(1.0, std::fabs(expected));
    }
    if (!matches) fail(subject, check, bar, length, actual, expected);
}

void require(bool condition, const char* subject, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s: %s\n", subject, message);
        std::exit(1);
    }
}

// --- the functions computed directly over their window -------------------

// The last `length` non-na first sources, oldest first; empty when the tape
// holds fewer.
std::vector<double> last_valid(const std::vector<Row>& seen, std::size_t length) {
    std::vector<double> window;
    for (std::size_t i = seen.size(); i != 0 && window.size() != length; --i) {
        if (!is_missing(seen[i - 1].a)) window.push_back(seen[i - 1].a);
    }
    if (window.size() != length) return {};
    std::reverse(window.begin(), window.end());
    return window;
}

double mean_of(const std::vector<double>& window) {
    double sum = 0.0;
    for (double value : window) sum += value;
    return sum / static_cast<double>(window.size());
}

double present_range(const std::vector<Row>& seen, std::size_t length) {
    const auto window = last_valid(seen, length);
    if (window.empty()) return missing();
    const auto ends = std::minmax_element(window.begin(), window.end());
    return *ends.second - *ends.first;
}

// math.sum: the last `length` non-na sources; an na bar holds the sum.
double sum_model(const std::vector<Row>& seen, std::size_t length) {
    const std::vector<double> window = last_valid(seen, length);
    if (window.empty()) return missing();
    double sum = 0.0;
    for (double value : window) sum += value;
    return sum;
}

// ta.stdev: the last `length` non-na sources; an na bar holds the value.
double stdev_model(const std::vector<Row>& seen, std::size_t length, bool biased) {
    const std::vector<double> window = last_valid(seen, length);
    if (window.empty()) return missing();
    const double mean = mean_of(window);
    double squares = 0.0;
    for (double value : window) squares += (value - mean) * (value - mean);
    const double denominator = static_cast<double>(biased ? length : length - 1);
    return denominator > 0.0 ? std::sqrt(squares / denominator) : missing();
}

// ta.variance: the last `length` non-na sources; an na bar answers na.
double variance_model(const std::vector<Row>& seen, std::size_t length, bool biased) {
    if (is_missing(seen.back().a)) return missing();
    const std::vector<double> window = last_valid(seen, length);
    if (window.empty()) return missing();
    const double mean = mean_of(window);
    double squares = 0.0;
    for (double value : window) squares += (value - mean) * (value - mean);
    const double denominator = static_cast<double>(biased ? length : length - 1);
    return denominator > 0.0 ? squares / denominator : missing();
}

// ta.dev: the mean absolute deviation of the last `length` non-na sources.
double dev_model(const std::vector<Row>& seen, std::size_t length) {
    if (is_missing(seen.back().a)) return missing();
    const std::vector<double> window = last_valid(seen, length);
    if (window.empty()) return missing();
    const double mean = mean_of(window);
    double deviation = 0.0;
    for (double value : window) deviation += std::fabs(value - mean);
    return deviation / static_cast<double>(length);
}

double median_model(const std::vector<Row>& seen, std::size_t length) {
    if (is_missing(seen.back().a)) return missing();
    std::vector<double> window = last_valid(seen, length);
    if (window.empty()) return missing();
    std::sort(window.begin(), window.end());
    if (length % 2 == 1) return window[length / 2];
    return (window[length / 2 - 1] + window[length / 2]) / 2.0;
}

// ta.mode: the most frequent value, the smallest of several.
double mode_model(const std::vector<Row>& seen, std::size_t length) {
    if (is_missing(seen.back().a)) return missing();
    const std::vector<double> window = last_valid(seen, length);
    if (window.empty()) return missing();
    double best = window.front();
    std::ptrdiff_t best_count = 0;
    for (double value : window) {
        const std::ptrdiff_t count = std::count(window.begin(), window.end(), value);
        if (count > best_count || (count == best_count && value < best)) {
            best = value;
            best_count = count;
        }
    }
    return best;
}

// ta.range over the last `length` bars of a tape without na.
double range_model(const std::vector<Row>& seen, std::size_t length) {
    if (seen.size() < length) return missing();
    double high = seen.back().a;
    double low = seen.back().a;
    for (std::size_t i = seen.size() - length; i != seen.size(); ++i) {
        high = std::max(high, seen[i].a);
        low = std::min(low, seen[i].a);
    }
    return high - low;
}

// ta.percentrank: the share of the `length` earlier sources that are at most
// the current one, over `length` (an na value counts for nothing).
double percentrank_model(const std::vector<Row>& seen, std::size_t length) {
    if (seen.size() < length + 1) return missing();
    const double current = seen.back().a;
    int count = 0;
    for (std::size_t i = seen.size() - 1 - length; i != seen.size() - 1; ++i) {
        if (seen[i].a <= current) ++count;
    }
    return static_cast<double>(count) / static_cast<double>(length) * 100.0;
}

// ta.percentile_linear_interpolation over the last `length` calls, ranked in
// call order: each value enters before the first held value greater than it.
double percentile_model(const std::vector<Row>& seen, std::size_t length) {
    if (seen.size() < length) return missing();
    std::vector<double> ranked;
    for (std::size_t i = seen.size() - length; i != seen.size(); ++i) {
        const double value = seen[i].a;
        const auto at = std::find_if(ranked.begin(), ranked.end(),
                                     [&](double held) { return held > value; });
        ranked.insert(at, value);
    }
    const double n = static_cast<double>(length);
    const double k = std::min(std::max(seen.back().pct / 100.0 * n - 0.5, 0.0), n - 1.0);
    const std::size_t lower = static_cast<std::size_t>(std::floor(k));
    if (lower + 1 >= length) return ranked[length - 1];
    const double fraction = k - static_cast<double>(lower);
    return ranked[lower] * (1.0 - fraction) + ranked[lower + 1] * fraction;
}

// ta.correlation over the last `length` pairs, na pairs included.
double correlation_model(const std::vector<Row>& seen, std::size_t length) {
    if (seen.size() < length) return missing();
    double sx = 0.0, sy = 0.0, sxx = 0.0, syy = 0.0, sxy = 0.0;
    for (std::size_t i = seen.size() - length; i != seen.size(); ++i) {
        const double x = seen[i].a;
        const double y = seen[i].b;
        sx += x;
        sy += y;
        sxx += x * x;
        syy += y * y;
        sxy += x * y;
    }
    const double n = static_cast<double>(length);
    const double denominator = std::sqrt((n * sxx - sx * sx) * (n * syy - sy * sy));
    if (denominator == 0.0) return 0.0;
    return (n * sxy - sx * sy) / denominator;
}

// --- the checks every class gets ------------------------------------------

// make_fixed(length) builds the fixed-length class; series_call(series, row,
// length, again) and fixed_call(fixed, row, again) make one call (again:
// recompute); model(seen, length) is the function over the tape so far.
template <class Series, class MakeFixed, class SeriesCall, class FixedCall, class Model>
void check(const char* subject, MakeFixed make_fixed, SeriesCall series_call,
           FixedCall fixed_call, Model model, bool model_tape_without_na) {
    // 1. Keep the fixed reference wherever the current window has no gap.
    for (int length : {1, 2, 5}) {
        Series series;
        auto fixed = make_fixed(length);
        std::vector<Row> range_rows;
        const auto reference = [&](const Row& tick, bool again) {
            const double native = fixed_call(fixed, tick, again);
            if constexpr (std::is_same_v<Series, pf::source::SeriesRange>) {
                // measured on TradingView with owned scripts, 2026-12-03
                if (again) range_rows.back() = tick;
                else range_rows.push_back(tick);
                const auto width = std::min<std::size_t>(length, range_rows.size());
                if (std::any_of(range_rows.end() - width, range_rows.end(),
                                [](const Row& r) { return is_missing(r.a); }))
                    return present_range(range_rows, length);
            }
            return native;
        };
        for (int bar = 0; bar != kBars; ++bar) {
            const Row row = tape(bar);
            if (bar % 4 == 2) {
                const Row first = provisional(bar);
                const double series_first = series_call(series, first, length, false);
                const double fixed_first = reference(first, false);
                require_same(subject, "constant length, provisional values", bar, length,
                             series_first, fixed_first);
                const double series_final = series_call(series, row, length, true);
                const double fixed_final = reference(row, true);
                require_same(subject, "constant length, recomputed", bar, length,
                             series_final, fixed_final);
            } else {
                const double series_value = series_call(series, row, length, false);
                const double fixed_value = reference(row, false);
                require_same(subject, "constant length", bar, length, series_value,
                             fixed_value);
            }
        }
    }

    // 2. A length that changes on every call: the function over the window.
    {
        Series series;
        std::vector<Row> seen;
        for (int bar = 0; bar != kBars; ++bar) {
            const Row row = model_tape_without_na ? tape_without_na(bar) : tape(bar);
            seen.push_back(row);
            const int length = changing_length(bar);
            const double actual = series_call(series, row, length, false);
            const double expected = model(seen, static_cast<std::size_t>(length));
            require_close(subject, "changing length", bar, length, actual, expected);
        }
        pf::OwnedStorage storage;
        series.observe_owned_storage(storage);
        require(storage.usage().logical_payload_bytes > 0, subject,
                "the retained inputs are reported as owned storage");
    }

    // 3. recompute() runs the call again from the state the call found, with
    //    the same length (even bars) or another one (odd bars).
    {
        Series once;
        Series twice;
        for (int bar = 0; bar != kBars; ++bar) {
            const Row row = tape(bar);
            const int length = changing_length(bar);
            const double expected = series_call(once, row, length, false);
            series_call(twice, provisional(bar),
                        bar % 2 == 0 ? length : other_length(length), false);
            const double actual = series_call(twice, row, length, true);
            require_close(subject, "recompute", bar, length, actual, expected);
        }
    }

    // A copy continues on its own from the copied state.
    {
        Series original;
        for (int bar = 0; bar != 12; ++bar) series_call(original, tape(bar), 3, false);
        Series copy(original);
        for (int bar = 12; bar != 24; ++bar) {
            const Row row = tape(bar);
            const int length = changing_length(bar);
            const double from_copy = series_call(copy, row, length, false);
            const double from_original = series_call(original, row, length, false);
            require_same(subject, "copy", bar, length, from_copy, from_original);
        }
    }
}

template <class Call>
std::string stop_text(Call call) {
    try {
        call();
    } catch (const std::runtime_error& error) {
        return error.what();
    }
    return std::string();
}

// SeriesSma's text for `length`, with `function` in place of 'sma'.
std::string sma_stop_text(double length, const char* function) {
    std::string text = stop_text([length] {
        pf::source::SeriesSma sma;
        sma.compute(1.0, length);
    });
    const std::string from = "'sma'";
    const std::size_t at = text.find(from);
    if (at != std::string::npos) {
        text.replace(at, from.size(), "'" + std::string(function) + "'");
    }
    return text;
}

void require_text(const char* subject, const char* check, double length,
                  const std::string& actual, const std::string& expected) {
    if (expected.empty() || actual != expected) {
        std::fprintf(stderr, "FAIL: %s: %s, length %g: got \"%s\", expected \"%s\"\n", subject,
                     check, length, actual.c_str(), expected.c_str());
        std::exit(1);
    }
}

// 4. The length is checked as SeriesSma checks it, with the function's name.
template <class Series, class SeriesCall>
void check_length(const char* subject, const char* function, SeriesCall series_call) {
    const double invalid[] = {0.0, -3.0, 0.5, missing(),
                              std::numeric_limits<double>::infinity()};
    for (double length : invalid) {
        Series series;
        const std::string actual =
            stop_text([&] { series_call(series, tape(0), length, false); });
        require_text(subject, "invalid length", length, actual,
                     sma_stop_text(length, function));
    }
    {
        // A cap of 3 bars back admits a length of 4 and refuses 6.
        pf::detail::TaLookbackScope cap(3);
        Series series;
        const std::string actual = stop_text([&] { series_call(series, tape(0), 6.0, false); });
        require_text(subject, "length beyond the lookback cap", 6.0, actual,
                     sma_stop_text(6.0, function));
        const std::string accepted =
            stop_text([&] { series_call(series, tape(0), 4.0, false); });
        require(accepted.empty(), subject, "a length within the lookback cap is accepted");
    }
    {
        // A window far longer than the inputs held answers na and builds nothing.
        Series series;
        for (double length : {1e18, 1e30}) {
            const double value = series_call(series, tape(0), length, false);
            require(is_missing(value), subject, "a very long window answers na");
        }
        const double value = series_call(series, tape(1), 1.0, false);
        require(!is_missing(value), subject, "a length of one answers on the next call");
    }
}

template <class Series>
double one_source(Series& series, const Row& row, double length, bool again) {
    return again ? series.recompute(row.a, length) : series.compute(row.a, length);
}

template <class Fixed>
double one_source_fixed(Fixed& fixed, const Row& row, bool again) {
    return again ? fixed.recompute(row.a) : fixed.compute(row.a);
}

void check_classes() {
    using pf::source::SeriesCorrelation;
    using pf::source::SeriesDev;
    using pf::source::SeriesMathSum;
    using pf::source::SeriesMedian;
    using pf::source::SeriesMode;
    using pf::source::SeriesPercentileLinear;
    using pf::source::SeriesPercentrank;
    using pf::source::SeriesRange;
    using pf::source::SeriesStdev;
    using pf::source::SeriesVariance;

    check<SeriesMathSum>(
        "math.sum", [](int length) { return pf::math::Sum(length); },
        [](SeriesMathSum& series, const Row& row, double length, bool again) {
            return one_source(series, row, length, again);
        },
        [](pf::math::Sum& fixed, const Row& row, bool again) {
            return one_source_fixed(fixed, row, again);
        },
        sum_model, false);

    for (bool biased : {true, false}) {
        check<SeriesStdev>(
            biased ? "ta.stdev" : "ta.stdev, unbiased",
            [biased](int length) { return pf::ta::StdDev(length, biased); },
            [biased](SeriesStdev& series, const Row& row, double length, bool again) {
                return again ? series.recompute(row.a, biased, length)
                             : series.compute(row.a, biased, length);
            },
            [](pf::ta::StdDev& fixed, const Row& row, bool again) {
                return one_source_fixed(fixed, row, again);
            },
            [biased](const std::vector<Row>& seen, std::size_t length) {
                return stdev_model(seen, length, biased);
            },
            false);
        check<SeriesVariance>(
            biased ? "ta.variance" : "ta.variance, unbiased",
            [biased](int length) { return pf::ta::Variance(length, biased); },
            [biased](SeriesVariance& series, const Row& row, double length, bool again) {
                return again ? series.recompute(row.a, biased, length)
                             : series.compute(row.a, biased, length);
            },
            [](pf::ta::Variance& fixed, const Row& row, bool again) {
                return one_source_fixed(fixed, row, again);
            },
            [biased](const std::vector<Row>& seen, std::size_t length) {
                return variance_model(seen, length, biased);
            },
            false);
    }

    check<SeriesDev>(
        "ta.dev", [](int length) { return pf::ta::Dev(length); },
        [](SeriesDev& series, const Row& row, double length, bool again) {
            return one_source(series, row, length, again);
        },
        [](pf::ta::Dev& fixed, const Row& row, bool again) {
            return one_source_fixed(fixed, row, again);
        },
        dev_model, false);

    check<SeriesMedian>(
        "ta.median", [](int length) { return pf::ta::Median(length); },
        [](SeriesMedian& series, const Row& row, double length, bool again) {
            return one_source(series, row, length, again);
        },
        [](pf::ta::Median& fixed, const Row& row, bool again) {
            return one_source_fixed(fixed, row, again);
        },
        median_model, false);

    check<SeriesMode>(
        "ta.mode", [](int length) { return pf::ta::Mode(length); },
        [](SeriesMode& series, const Row& row, double length, bool again) {
            return one_source(series, row, length, again);
        },
        [](pf::ta::Mode& fixed, const Row& row, bool again) {
            return one_source_fixed(fixed, row, again);
        },
        mode_model, false);

    // The direct range is over a tape without na: with na in the window the
    // series-length highest and lowest follow their own documented rule, which
    // check_range_by_hand holds ta.range to on values written by hand.
    check<SeriesRange>(
        "ta.range", [](int length) { return pf::ta::Range(length); },
        [](SeriesRange& series, const Row& row, double length, bool again) {
            return one_source(series, row, length, again);
        },
        [](pf::ta::Range& fixed, const Row& row, bool again) {
            return one_source_fixed(fixed, row, again);
        },
        range_model, true);

    check<SeriesPercentrank>(
        "ta.percentrank", [](int length) { return pf::ta::PercentRank(length); },
        [](SeriesPercentrank& series, const Row& row, double length, bool again) {
            return one_source(series, row, length, again);
        },
        [](pf::ta::PercentRank& fixed, const Row& row, bool again) {
            return one_source_fixed(fixed, row, again);
        },
        percentrank_model, false);

    check<SeriesPercentileLinear>(
        "ta.percentile_linear_interpolation",
        [](int length) { return pf::ta::PercentileLinearInterpolation(length); },
        [](SeriesPercentileLinear& series, const Row& row, double length, bool again) {
            return again ? series.recompute(row.a, row.pct, length)
                         : series.compute(row.a, row.pct, length);
        },
        [](pf::ta::PercentileLinearInterpolation& fixed, const Row& row, bool again) {
            return again ? fixed.recompute(row.a, row.pct) : fixed.compute(row.a, row.pct);
        },
        percentile_model, false);

    check<SeriesCorrelation>(
        "ta.correlation", [](int length) { return pf::ta::Correlation(length); },
        [](SeriesCorrelation& series, const Row& row, double length, bool again) {
            return again ? series.recompute(row.a, row.b, length)
                         : series.compute(row.a, row.b, length);
        },
        [](pf::ta::Correlation& fixed, const Row& row, bool again) {
            return again ? fixed.recompute(row.a, row.b) : fixed.compute(row.a, row.b);
        },
        correlation_model, false);
}

void check_lengths() {
    using pf::source::SeriesCorrelation;
    using pf::source::SeriesDev;
    using pf::source::SeriesMathSum;
    using pf::source::SeriesMedian;
    using pf::source::SeriesMode;
    using pf::source::SeriesPercentileLinear;
    using pf::source::SeriesPercentrank;
    using pf::source::SeriesRange;
    using pf::source::SeriesStdev;
    using pf::source::SeriesVariance;

    check_length<SeriesMathSum>("math.sum", "sum", one_source<SeriesMathSum>);
    check_length<SeriesStdev>("ta.stdev", "stdev", one_source<SeriesStdev>);
    check_length<SeriesVariance>("ta.variance", "variance", one_source<SeriesVariance>);
    check_length<SeriesDev>("ta.dev", "dev", one_source<SeriesDev>);
    check_length<SeriesMedian>("ta.median", "median", one_source<SeriesMedian>);
    check_length<SeriesMode>("ta.mode", "mode", one_source<SeriesMode>);
    check_length<SeriesRange>("ta.range", "range", one_source<SeriesRange>);
    check_length<SeriesPercentrank>("ta.percentrank", "percentrank",
                                    one_source<SeriesPercentrank>);
    check_length<SeriesPercentileLinear>(
        "ta.percentile_linear_interpolation", "percentile_linear_interpolation",
        [](SeriesPercentileLinear& series, const Row& row, double length, bool again) {
            return again ? series.recompute(row.a, row.pct, length)
                         : series.compute(row.a, row.pct, length);
        });
    check_length<SeriesCorrelation>(
        "ta.correlation", "correlation",
        [](SeriesCorrelation& series, const Row& row, double length, bool again) {
            return again ? series.recompute(row.a, row.b, length)
                         : series.compute(row.a, row.b, length);
        });
}

// The two-argument forms of ta.stdev and ta.variance are biased = true, and
// ta.range is the series-length highest minus the series-length lowest on a
// tape with na bars and a changing length.
void check_forms() {
    pf::source::SeriesStdev stdev_short;
    pf::source::SeriesStdev stdev_long;
    pf::source::SeriesVariance variance_short;
    pf::source::SeriesVariance variance_long;
    pf::source::SeriesRange range;
    pf::source::SeriesHighest highest;
    pf::source::SeriesLowest lowest;
    for (int bar = 0; bar != kBars; ++bar) {
        const double source = tape(bar).a;
        const int length = changing_length(bar);
        require_same("ta.stdev", "two-argument form", bar, length,
                     stdev_short.compute(source, length),
                     stdev_long.compute(source, true, length));
        require_same("ta.variance", "two-argument form", bar, length,
                     variance_short.compute(source, length),
                     variance_long.compute(source, true, length));
        const double high = highest.compute(source, length);
        const double low = lowest.compute(source, length);
        const double expected =
            is_missing(high) || is_missing(low) ? missing() : high - low;
        require_same("ta.range", "highest minus lowest", bar, length,
                     range.compute(source, length), expected);
    }
}

// measured on TradingView with owned scripts, 2026-12-03
void check_range_warmup() {
    constexpr int length = 5;
    const double values[] = {missing(), 10, missing(), 14, 11, missing(), 9, 13, missing()};
    pf::source::SeriesRange range;
    std::vector<Row> seen;
    for (double value : values) {
        const int bar = static_cast<int>(seen.size());
        seen.push_back({value, 0, 0});
        require_same("ta.range", "present-sample warm-up", bar, length,
                     range.compute(value, length), present_range(seen, length));
    }
}

// measured on TradingView with owned scripts, 2026-12-03
void changing_range_warmup() {
    struct Call { double source; int length; };
    const Call calls[] = {{missing(), 1}, {10, 2}, {missing(), 3}, {14, 2}, {missing(), 4},
                          {11, 3}, {9, 5}, {missing(), 4}, {13, 5}};
    pf::source::SeriesRange range;
    std::vector<Row> seen;
    for (const Call& call : calls) {
        const int bar = static_cast<int>(seen.size());
        seen.push_back({call.source, 0, 0});
        require_same("ta.range", "changing length, present-sample warm-up", bar, call.length,
                     range.compute(call.source, call.length), present_range(seen, call.length));
    }
}

void range_gap_rows() {
    const double x = missing();
    struct Bar { double source; int length; double range; };
    const auto fixed = [](std::initializer_list<Bar> bars) {
        const int length = bars.begin()->length;
        pf::ta::Range range(length, pf::ta::ExtremeWindow::CallWindow);
        int i = 0;
        for (const auto& bar : bars) {
            require_same("ta.range", "fixed present samples", i++, length,
                         range.compute(bar.source), bar.range);
        }
    };
    const auto series = [](std::initializer_list<Bar> bars) {
        pf::source::SeriesRange range;
        int i = 0;
        for (const auto& bar : bars) {
            require_same("ta.range", "current length of present samples", i++, bar.length,
                         range.compute(bar.source, bar.length), bar.range);
        }
    };

    // measured on TradingView with owned scripts (2026-12-03)
    series({{11, 1, 0}, {3, 2, 8}, {7, 2, 4}, {x, 3, 8},
            // measured on TradingView with owned scripts (2026-12-04)
            {6, 3, 4}, {4, 2, 2}});
    // measured on TradingView with owned scripts (2026-12-03)
    series({{4, 1, 0}, {14, 2, 10}, {8, 3, 10}, {6, 2, 2}, {9, 2, 3},
            {x, 4, 8}, {x, 1, 0},
            // measured on TradingView with owned scripts (2026-12-04)
            {5, 4, 4}, {7, 3, 4}});
    // measured on TradingView with owned scripts (2026-12-03)
    fixed({{9, 3, x}, {3, 3, x}, {7, 3, 6}, {x, 3, 6},
           // measured on TradingView with owned scripts (2026-12-04)
           {6, 3, 4}, {5, 3, 2}});
    // measured on TradingView with owned scripts (2026-12-03)
    fixed({{4, 4, x}, {1, 4, x}, {8, 4, x}, {7, 4, 7}, {6, 4, 7},
           {x, 4, 7}, {x, 4, 7},
           // measured on TradingView with owned scripts (2026-12-04)
           {5, 4, 3}, {4, 4, 3}});
    // measured on TradingView with owned scripts (2026-12-03)
    const std::initializer_list<Bar> warmup =
        {{9, 5, x}, {8, 5, x}, {7, 5, x}, {x, 5, x}, {2, 5, x}, {1, 5, 8}};
    fixed(warmup);
    series(warmup);
    // measured on TradingView with owned scripts (2026-12-03)
    series({{9, 1, 0}, {8, 3, x}, {7, 2, 1}, {x, 4, x}, {2, 5, x}, {1, 5, 8},
            {x, 6, x}, {x, 3, 6}});
    // measured on TradingView with owned scripts (2026-12-03)
    fixed({{9, 5, x}, {8, 5, x}, {x, 5, x}, {7, 5, x}, {2, 5, x},
           // measured on TradingView with owned scripts (2026-12-04)
           {1, 5, 8}});
}

struct ExtremeBar { double source; int length; double high, offset; };

template <class Sample>
void check_extreme_bars(std::initializer_list<ExtremeBar> bars, Sample sample) {
    int i = 0;
    for (const auto& b : bars) {
        pf::ta::BarContextScope chart(40 + i, 40);
        const auto answers = sample(b);
        require_same("ta.highest", "present values", i, b.length, answers.high, b.high);
        require_same("ta.lowest", "present values", i, b.length, answers.low, -b.high);
        require_same("ta.highestbars", "newest winning bar", i, b.length, answers.hb, b.offset);
        require_same("ta.lowestbars", "newest winning bar", i, b.length, answers.lb, b.offset);
        ++i;
    }
}

void extreme_gap_rows() {
    struct Answers { double high, low, hb, lb; };
    const auto fixed = [](std::initializer_list<ExtremeBar> bars) {
        const int n = bars.begin()->length;
        const auto policy = pf::ta::ExtremeWindow::CallWindow;
        pf::ta::Highest high(n, policy);
        pf::ta::Lowest low(n, policy);
        pf::ta::HighestBars hb(n, policy);
        pf::ta::LowestBars lb(n, policy);
        check_extreme_bars(bars, [&](const ExtremeBar& b) {
            return Answers{high.compute(b.source), low.compute(-b.source),
                           hb.compute(b.source), lb.compute(-b.source)};
        });
    };
    const auto series = [](std::initializer_list<ExtremeBar> bars) {
        pf::source::SeriesHighest high;
        pf::source::SeriesLowest low;
        pf::source::SeriesHighestBars hb;
        pf::source::SeriesLowestBars lb;
        check_extreme_bars(bars, [&](const ExtremeBar& b) {
            return Answers{high.compute(b.source, b.length), low.compute(-b.source, b.length),
                           hb.compute(b.source, b.length), lb.compute(-b.source, b.length)};
        });
    };
    const double x = missing();
    // measured on TradingView with owned scripts (2026-12-04)
    // Recorded on TradingView (TA reading).
    fixed({{9, 3, x, x}, {3, 3, x, x}, {5, 3, 9, -2}, {x, 3, 9, -3},
           {4, 3, 5, -2}, {4, 3, 5, -3}, {2, 3, 4, -1}});
    // measured on TradingView with owned scripts (2026-12-04)
    // Recorded on TradingView (TA reading).
    series({{12, 1, 12, -0.0}, {4, 2, 12, -1}, {7, 1, 7, -0.0}, {x, 3, 12, -3},
            {7, 2, 7, -0.0}, {5, 3, 7, -1}, {3, 4, 7, -2}});
    // measured on TradingView with owned scripts (2026-12-04)
    fixed({{7, 4, x, x}, {10, 4, x, x}, {5, 4, x, x}, {6, 4, 10, -2}, {4, 4, 10, -3},
           {x, 4, 10, -4}, {x, 4, 10, -5}, {3, 4, 6, -4}, {2, 4, 6, -5}});
    // measured on TradingView with owned scripts (2026-12-04)
    const std::initializer_list<ExtremeBar> early = {
        {12, 4, x, x}, {x, 4, x, x}, {5, 4, x, x}, {7, 4, 12, -3}, {3, 4, 12, -4}, {2, 4, 7, -2}};
    fixed(early);
    series(early);
    // measured on TradingView with owned scripts (2026-12-04)
    const std::initializer_list<ExtremeBar> boundary = {
        {12, 4, x, x}, {3, 4, x, x}, {5, 4, x, x}, {x, 4, 12, -3}, {4, 4, 12, -4}, {1, 4, 5, -3}};
    fixed(boundary);
    series(boundary);
}

// Pins equality with the kernel on complete sources, including warm-up.
void range_complete_sources() {
    for (int length = 1; length <= 11; ++length) {
        pf::source::SeriesRange series;
        pf::ta::Range fixed(length);
        for (int bar = 0; bar < kBars; ++bar) {
            const double source = (7 * bar + bar / 3) % 11 - 5;
            require_same("ta.range", "complete source vs kernel", bar, length,
                         series.compute(source, length), fixed.compute(source));
        }
    }
}

// Each range is the highest minus the lowest of the requested present
// samples. For example, bar 5 reads 12, 11, 9 and 9.5 across bar 3's gap.
void check_range_by_hand() {
    struct HandRow {
        double source;
        int length;
        double highest;
        double lowest;
        double range;
    };
    const double none = missing();
    const HandRow rows[] = {
        {10.0, 2, none, none, none}, {12.0, 2, 12.0, 10.0, 2.0}, {11.0, 3, 12.0, 10.0, 2.0},
        // expectation corrected: TradingView, measured 2026-12-02, returns the extremum of the call's own last 2 non-na values
        {none, 2, 12.0, 11.0, 1.0}, {9.0, 1, 9.0, 9.0, 0.0},
        // expectation corrected: TradingView, measured 2026-12-02, returns the extremum of the call's own last 4 non-na values
        {9.5, 4, 12.0, 9.0, 3.0},   {13.0, 2, 13.0, 9.5, 3.5},
        // expectation corrected: TradingView, measured 2026-12-02, returns the extremum of the call's own last 3 non-na values
        {none, 3, 13.0, 9.0, 4.0},
        // expectation corrected: TradingView, measured 2026-12-02, returns the extremum of the call's own last 2 non-na values
        {8.0, 2, 13.0, 8.0, 5.0},
        // expectation corrected: TradingView, measured 2026-12-02, returns the extremum of the call's own last 4 non-na values
        {8.5, 4, 13.0, 8.0, 5.0},   {7.5, 4, 13.0, 7.5, 5.5},
        // expectation corrected: TradingView, measured 2026-12-02, returns the extremum of the call's own last 5 non-na values
        {9.0, 5, 13.0, 7.5, 5.5},
        {6.0, 5, 9.0, 6.0, 3.0},     {7.0, 3, 9.0, 6.0, 3.0},
    };
    const int count = static_cast<int>(sizeof rows / sizeof rows[0]);
    pf::source::SeriesRange range;
    int decided = 0;
    for (int bar = 0; bar != count; ++bar) {
        const HandRow& row = rows[bar];
        // The table agrees with itself: the range column is the highest
        // minus the lowest, na where either is.
        require_same("ta.range", "the hand-written columns", bar, row.length, row.range,
                     is_missing(row.highest) || is_missing(row.lowest)
                         ? missing()
                         : row.highest - row.lowest);
        require_same("ta.range", "written by hand", bar, row.length,
                     range.compute(row.source, row.length), row.range);
        // The range of the values that are not na among the last `length`
        // bars: what a window that skipped its na members would answer.
        double skipping = missing();
        if (bar + 1 >= row.length) {
            double high = missing();
            double low = missing();
            for (int i = bar + 1 - row.length; i <= bar; ++i) {
                const double value = rows[i].source;
                if (is_missing(value)) continue;
                if (is_missing(high) || value > high) high = value;
                if (is_missing(low) || value < low) low = value;
            }
            if (!is_missing(high)) skipping = high - low;
        }
        const bool same = is_missing(row.range) ? is_missing(skipping)
                                                : (!is_missing(skipping) &&
                                                   bits(skipping) == bits(row.range));
        if (!same) ++decided;
    }
    if (decided < 5) {
        std::fprintf(stderr,
                     "FAIL: ta.range: written by hand NOT COMPARED: the rows differ from the "
                     "na-skipping range on %d bars, at least 5 expected\n",
                     decided);
        std::exit(1);
    }
}

// A site that has recorded more inputs than one storage page holds: the
// retained inputs grow twice, the constant-length values stay the
// fixed-length class's, and a long window reads back across the pages.
void check_long_history() {
    const int bars = 3000;
    const int long_window = 2500;
    pf::source::SeriesMathSum series;
    pf::math::Sum fixed(3);
    std::vector<Row> seen;
    for (int bar = 0; bar != bars; ++bar) {
        const Row row = tape(bar % kBars);
        seen.push_back(row);
        const double series_value = series.compute(row.a, 3);
        const double fixed_value = fixed.compute(row.a);
        require_same("math.sum", "long history, constant length", bar, 3, series_value,
                     fixed_value);
    }
    const Row row = tape(7);
    seen.push_back(row);
    const double actual = series.compute(row.a, long_window);
    const double expected = sum_model(seen, static_cast<std::size_t>(long_window));
    require(!is_missing(expected), "math.sum", "the long window is full on the long tape");
    require_close("math.sum", "long history, long window", bars, long_window, actual, expected);
}

}  // namespace

int main() {
#if !defined(PINEFORGE_HAS_PINE_SERIES_STDEV) || !defined(PINEFORGE_HAS_PINE_SERIES_VARIANCE) || \
    !defined(PINEFORGE_HAS_PINE_SERIES_DEV) || !defined(PINEFORGE_HAS_PINE_SERIES_RANGE) || \
    !defined(PINEFORGE_HAS_PINE_SERIES_MEDIAN) || !defined(PINEFORGE_HAS_PINE_SERIES_MODE) || \
    !defined(PINEFORGE_HAS_PINE_SERIES_PERCENTRANK) || \
    !defined(PINEFORGE_HAS_PINE_SERIES_PERCENTILELINEAR) || \
    !defined(PINEFORGE_HAS_PINE_SERIES_CORRELATION) || !defined(PINEFORGE_HAS_PINE_SERIES_MATHSUM)
#error "pine_ta_series_stats.hpp must define one feature macro per class"
#endif
    range_gap_rows();
    extreme_gap_rows();
    check_range_warmup();
    changing_range_warmup();
    range_complete_sources();
    check_classes();
    check_lengths();
    check_forms();
    check_range_by_hand();
    check_long_history();
    {
        // The same checks with a lookback cap of 4 bars: lengths up to 5 are
        // admitted and each site keeps a ring of its last 6 inputs.
        pf::detail::TaLookbackScope cap(4);
        check_classes();
        check_forms();
    }
    std::printf("PASS: series-length statistics classes\n");
    return 0;
}
