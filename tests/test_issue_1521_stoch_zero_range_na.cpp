#include <pineforge/na.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <vector>

// ta.stoch(source, high, low, length) is
//   100 * (source - lowest(low, length)) / (highest(high, length) - lowest(low, length)).
// A call written ta.stoch(high, low, close, 14) reads the bar's high as the source, the bar's low as
// the upper bound and the bar's close as the lower bound, so its window range can be 0 on bars that
// have a range of their own, and its quotient can be x / 0 as well as 0 / 0.
//
// Values pinned here come from the recorded TradingView run of an eight-term script that makes this
// call (result note lines 12, 13, 16, 17 and 21); the bars are invented:
//   * before the zero range K is 100 and D is 100 (line 13);
//   * from the first bar whose window range is 0 K is na (lines 12, 16, 17), on the bar whose
//     numerator is not 0 (x / 0) and on the bars after it;
//   * D = sma(K, 3) stays 100 while K is na on all three bars of its window (lines 12, 21).
// The term `k > d ? 1 : -1` reads +1 on those bars in the same note (line 12). It is not asserted:
// the generated comparison answers false for an na operand (visit_expr.py _emit_float_relational in
// the code generator), so no ta.stoch value gives +1 there.

namespace {

constexpr int kLength = 14;

struct Bar {
    double high;
    double low;
    double close;
};

int failures = 0;

void check(const char* path, std::size_t bar, double actual, double expected) {
    if (actual == expected || (std::isnan(actual) && std::isnan(expected))) return;
    std::fprintf(stderr, "%s at bar %zu: expected %.17g, got %.17g\n", path, bar, expected, actual);
    ++failures;
}

// Level 100. Bars 0-23 move (closes 95 to 99, highs up to 101). Bars 24-36 sit at the level. Bar 37
// has a high of 105 and its window holds only closes of 100 and lows of 100: the first zero range,
// with a numerator of 5. Bars 38-44 sit at the level again, bar 41 with a low of 95.
constexpr std::size_t kFirstZeroRange = 37;

std::vector<Bar> invented_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i < 24; ++i) {
        const double base = 95.0 + (i * 3) % 5;
        bars.push_back({base + 2.0, base - 1.0, base});
    }
    for (int i = 24; i < 37; ++i) bars.push_back({100.0, 100.0, 100.0});
    bars.push_back({105.0, 100.0, 100.0});
    for (int i = 38; i < 45; ++i)
        bars.push_back(i == 41 ? Bar{100.0, 95.0, 100.0} : Bar{100.0, 100.0, 100.0});
    return bars;
}

void test_zero_range_is_na_and_the_average_holds() {
    const std::vector<Bar> bars = invented_bars();
    pineforge::ta::Stoch fixed(kLength);
    pineforge::source::PineFixedStoch wrapped(kLength);
    pineforge::source::SeriesStoch series;
    pineforge::ta::SMA fixed_sma(3), wrapped_sma(3), series_sma(3);
    bool above_100 = false;

    for (std::size_t i = 0; i < bars.size(); ++i) {
        const Bar& bar = bars[i];
        // The call's own arguments: source = high, upper bound = low, lower bound = close.
        const double fixed_k = fixed.compute(bar.high, bar.low, bar.close);
        const double wrapped_k = wrapped.compute(bar.high, bar.low, bar.close);
        const double series_k = series.compute(bar.high, bar.low, bar.close, kLength);
        const double fixed_d = fixed_sma.compute(fixed_k);
        const double wrapped_d = wrapped_sma.compute(wrapped_k);
        const double series_d = series_sma.compute(series_k);
        if (i + 1 < static_cast<std::size_t>(kLength)) continue;

        double highest_low = bar.low, lowest_close = bar.close;
        for (std::size_t j = i + 1 - kLength; j < i; ++j) {
            highest_low = std::max(highest_low, bars[j].low);
            lowest_close = std::min(lowest_close, bars[j].close);
        }
        const double range = highest_low - lowest_close;
        check("zero range starts at the designed bar", i, range == 0.0 ? 1.0 : 0.0,
              i >= kFirstZeroRange ? 1.0 : 0.0);

        // K: the formula while the range is not 0 (above 100 stays above 100); na from the first
        // zero range on.
        const double expected_k = range == 0.0
            ? pineforge::na<double>()
            : 100.0 * (bar.high - lowest_close) / range;
        above_100 = above_100 || expected_k > 100.0;
        check("fixed K", i, fixed_k, expected_k);
        check("pine fixed K", i, wrapped_k, expected_k);
        check("series K", i, series_k, expected_k);

        // D: 100 once three bars of K = 100 have been averaged, through the zero range.
        if (i >= 26) {
            check("fixed D", i, fixed_d, 100.0);
            check("pine fixed D", i, wrapped_d, 100.0);
            check("series D", i, series_d, 100.0);
        }
    }
    check("a K above 100 was exercised", bars.size(), above_100 ? 1.0 : 0.0, 1.0);
}

}  // namespace

int main() {
    test_zero_range_is_na_and_the_average_holds();
    return failures == 0 ? 0 : 1;
}
