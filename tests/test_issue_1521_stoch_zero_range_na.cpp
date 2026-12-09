#include <pineforge/na.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/ta.hpp>
#include <pineforge/ta_compare_band.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <vector>

// ta.stoch(source, high, low, length) is
//   100 * (source - lowest(low, length)) / (highest(high, length) - lowest(low, length)).
// A call written ta.stoch(high, low, close, 14) reads the bar's high as the source, the bar's low as
// the upper bound and the bar's close as the lower bound, so its window range can be 0 on bars that
// have a range of their own, and its quotient can be x / 0 as well as 0 / 0.
//
// TradingView reads x / 0 as an infinity that is also na (recorded on a synthetic script, versions 5
// and 6 alike; measured on TradingView, 2026-12-09). Values pinned here come from that record
// (synthetic note lines) and from the recorded run of an eight-term script that makes the call
// (measured on TradingView, 2026-12-09; terms note line 13); the bars are invented:
//   * K is x / 0 with a positive numerator on every bar of the flat stretch, not 0 / 0 (lines 10, 11).
//     It keeps its sign: +infinity for a positive numerator (line 14, 15; the same holds for a
//     negative one, which only K is checked on here).
//   * Before the flat stretch K = 100 and D = sma(K, 3) = 100; K equals D (line 43, 64: x > y false,
//     x < y false, x >= y true, x <= y true, y > x false, y < x false, terms -1 and 1).
//   * On the flat stretch D stays 100: ta.sma skips the infinity (lines 22, 85). So K is above D
//     (line 45, 17: x > y true, x < y false, x >= y true, x <= y false, y > x false, y < x true) and the
//     term `k > d ? 1 : -1` is +1 and `k < d ? -1 : 1` is 1.
//   * ta.sma over plain na (0 / 0) holds its mean too (line 83).
// == and != on an infinity and na() of one are decided in generated code and are not asserted here.

namespace {

using pineforge::float_band_ge;
using pineforge::float_band_gt;
using pineforge::float_band_le;
using pineforge::float_band_lt;

constexpr int kLength = 14;
constexpr double kInfinity = std::numeric_limits<double>::infinity();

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

// x against y as the recorded script lists them: x > y, x < y, x >= y, x <= y, y > x, y < x, then
// x > y ? 1 : -1 and x < y ? -1 : 1. The engine's float_band_* are the predicates generated code
// lowers a script's float comparison to.
struct Fields {
    bool gt, lt, ge, le, y_gt_x, y_lt_x;
    int term_gt;
    int term_lt;
};

Fields fields_of(double x, double y) {
    Fields f{};
    f.gt = float_band_gt(x, y);
    f.lt = float_band_lt(x, y);
    f.ge = float_band_ge(x, y);
    f.le = float_band_le(x, y);
    f.y_gt_x = float_band_gt(y, x);
    f.y_lt_x = float_band_lt(y, x);
    f.term_gt = f.gt ? 1 : -1;
    f.term_lt = f.lt ? -1 : 1;
    return f;
}

void check_fields(const char* path, std::size_t bar, double k, double d, const Fields& want) {
    const Fields got = fields_of(k, d);
    if (got.gt == want.gt && got.lt == want.lt && got.ge == want.ge && got.le == want.le &&
        got.y_gt_x == want.y_gt_x && got.y_lt_x == want.y_lt_x && got.term_gt == want.term_gt &&
        got.term_lt == want.term_lt)
        return;
    std::fprintf(stderr,
                 "%s at bar %zu: K %.17g against D %.17g, fields (gt lt ge le y>x y<x term_gt term_lt) "
                 "expected (%d %d %d %d %d %d %d %d), got (%d %d %d %d %d %d %d %d)\n",
                 path, bar, k, d, want.gt, want.lt, want.ge, want.le, want.y_gt_x, want.y_lt_x,
                 want.term_gt, want.term_lt, got.gt, got.lt, got.ge, got.le, got.y_gt_x, got.y_lt_x,
                 got.term_gt, got.term_lt);
    ++failures;
}

constexpr Fields kEqual{false, false, true, true, false, false, -1, 1};
constexpr Fields kAbove{true, false, true, false, false, true, 1, 1};

// Level 100. Bars 0-23 move (closes 95 to 99, highs up to 101). Bars 24-36 sit at the level, so K is
// 100 from bar 24. Bars 37-43 have a high of 105 over lows and closes of 100: the window range is 0
// and the numerator is 5 on each of them (x / 0, never 0 / 0). Bar 44 has a high of 95: range 0 and a
// numerator of -5.
constexpr std::size_t kFirstZeroRange = 37;
constexpr std::size_t kLastPositiveNumerator = 43;

std::vector<Bar> invented_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i < 24; ++i) {
        const double base = 95.0 + (i * 3) % 5;
        bars.push_back({base + 2.0, base - 1.0, base});
    }
    for (int i = 24; i < 37; ++i) bars.push_back({100.0, 100.0, 100.0});
    for (int i = 37; i < 44; ++i) bars.push_back({105.0, 100.0, 100.0});
    bars.push_back({95.0, 100.0, 100.0});
    return bars;
}

void test_zero_range_is_infinite_and_the_term_reads_plus_one() {
    const std::vector<Bar> bars = invented_bars();
    pineforge::ta::Stoch fixed(kLength);
    pineforge::source::PineFixedStoch wrapped(kLength);
    pineforge::source::SeriesStoch series;
    pineforge::source::PineFixedSma fixed_sma(3), wrapped_sma(3), series_sma(3);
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
        const double numerator = bar.high - lowest_close;
        check("zero range starts at the designed bar", i, range == 0.0 ? 1.0 : 0.0,
              i >= kFirstZeroRange ? 1.0 : 0.0);
        if (range == 0.0) check("a zero range always has a numerator", i, numerator != 0.0 ? 1.0 : 0.0, 1.0);

        // K: the formula while the range is not 0 (a value above 100 stays above 100); the infinity
        // of the numerator's sign on a zero range.
        const double expected_k = range != 0.0 ? 100.0 * numerator / range
                                               : (numerator > 0.0 ? kInfinity : -kInfinity);
        above_100 = above_100 || (std::isfinite(expected_k) && expected_k > 100.0);
        check("fixed K", i, fixed_k, expected_k);
        check("pine fixed K", i, wrapped_k, expected_k);
        check("series K", i, series_k, expected_k);

        // D and the comparison of K with it, up to the last bar with a positive numerator.
        if (i < 26 || i > kLastPositiveNumerator) continue;
        check("fixed D", i, fixed_d, 100.0);
        check("pine fixed D", i, wrapped_d, 100.0);
        check("series D", i, series_d, 100.0);
        const Fields& want = i < kFirstZeroRange ? kEqual : kAbove;
        check_fields("fixed K against D", i, fixed_k, fixed_d, want);
        check_fields("pine fixed K against D", i, wrapped_k, wrapped_d, want);
        check_fields("series K against D", i, series_k, series_d, want);
    }
    check("a K above 100 was exercised", bars.size(), above_100 ? 1.0 : 0.0, 1.0);
}

void test_average_skips_an_infinite_source() {
    const double na = pineforge::na<double>();
    pineforge::source::PineFixedSma over_infinity(3);
    pineforge::source::PineFixedSma over_na(3);
    for (std::size_t i = 0; i < 8; ++i) {
        const bool run = i >= 3;
        const double after_infinity = over_infinity.compute(run ? kInfinity : 100.0);
        const double after_na = over_na.compute(run ? na : 100.0);
        if (i < 2) continue;
        check("average over an infinite source", i, after_infinity, 100.0);
        check("average over na", i, after_na, 100.0);
    }
}

}  // namespace

int main() {
    test_zero_range_is_infinite_and_the_term_reads_plus_one();
    test_average_skips_an_infinite_source();
    return failures == 0 ? 0 : 1;
}
