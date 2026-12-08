#include <pineforge/na.hpp>
#include <pineforge/source/pine_ta_series_osc.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <vector>

namespace {

constexpr int kLength = 14;

struct Bar {
    double source;
    double high;
    double low;
};

int failures = 0;

void check(const char* path, std::size_t bar, double actual, double expected) {
    if (actual == expected || (std::isnan(actual) && std::isnan(expected))) return;
    std::fprintf(stderr, "%s at bar %zu: expected %.17g, got %.17g\n", path, bar, expected, actual);
    ++failures;
}

// Flat-window stochastic rule measured on TradingView 2026-12-08; values on invented bars.
void test_flat_windows_hold_the_previous_value() {
    pineforge::ta::Stoch fixed(kLength);
    pineforge::source::SeriesStoch series;
    pineforge::ta::SMA fixed_sma(3), series_sma(3);
    std::vector<Bar> bars;
    double previous = pineforge::na<double>();

    const auto sample = [&](Bar bar) {
        const auto i = bars.size();
        bars.push_back(bar);
        double expected = pineforge::na<double>();
        bool flat = false;
        if (bars.size() >= kLength) {
            double high = bar.high, low = bar.low;
            for (auto j = bars.size() - kLength; j < i; ++j) {
                high = std::max(high, bars[j].high);
                low = std::min(low, bars[j].low);
            }
            flat = high == low;
            expected = flat ? previous : 100.0 * (bar.source - low) / (high - low);
        }
        const double fixed_value = fixed.compute(bar.source, bar.high, bar.low);
        const double series_value = series.compute(bar.source, bar.high, bar.low, kLength);
        check("fixed", i, fixed_value, expected);
        check("series", i, series_value, expected);

        if (flat) {
            // Engine-only check (recompute path), not measured on TradingView.
            // A temporary high on this bar must not become the value held on the next read.
            check("fixed provisional", i, fixed.recompute(bar.high + 1, bar.high + 1, bar.low), 100);
            check("series provisional", i,
                  series.recompute(bar.high + 1, bar.high + 1, bar.low, kLength), 100);
        }
        check("fixed recompute", i, fixed.recompute(bar.source, bar.high, bar.low), expected);
        check("series recompute", i, series.recompute(bar.source, bar.high, bar.low, kLength), expected);

        const double fixed_mean = fixed_sma.compute(fixed_value);
        const double series_mean = series_sma.compute(series_value);
        if (i >= kLength + 1 && (!std::isfinite(fixed_mean) || !std::isfinite(series_mean))) {
            std::fprintf(stderr, "SMA at bar %zu: fixed %.17g, series %.17g\n", i, fixed_mean, series_mean);
            ++failures;
        }
        previous = expected;
        return flat;
    };

    struct Run { int bars, full_windows; };
    for (Run run : {Run{20, 7}, Run{14, 1}, Run{13, 0}}) {
        for (int j = 0; j < 2 * kLength; ++j) {
            const double source = 100.0 + (bars.size() * 7) % 19;
            const double below = 1.0 + bars.size() % 5;
            sample({source, source + 8.0 - below, source - below});
        }
        const double value = bars.back().source;
        int full_windows = 0;
        for (int j = 0; j < run.bars; ++j)
            full_windows += sample({value, value, value});
        check("fully flat windows in run", bars.size() - 1, full_windows, run.full_windows);
    }
}

// Engine-only row: the first flat window stays na; not measured on TradingView.
void test_first_flat_window_stays_na() {
    pineforge::ta::Stoch fixed(kLength);
    pineforge::source::SeriesStoch series;
    for (int i = 0; i < kLength; ++i) {
        check("initial flat fixed", i, fixed.compute(42, 42, 42), pineforge::na<double>());
        check("initial flat series", i, series.compute(42, 42, 42, kLength), pineforge::na<double>());
    }
}

}  // namespace

int main() {
    test_flat_windows_hold_the_previous_value();
    test_first_flat_window_stays_na();
    return failures == 0 ? 0 : 1;
}
