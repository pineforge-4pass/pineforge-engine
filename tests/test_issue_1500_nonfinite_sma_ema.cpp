#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/str_utils.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

constexpr int kLength = 5;
constexpr int kGap = 11;

std::vector<Bar> invented_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i <= kGap + 200; ++i) {
        // The two EMA seed choices agree; the closes around the gap are distinct.
        const double close = i < kLength ? 37.0 : 43.0 + 3 * (i - kLength);
        bars.push_back({close, close, close, close, 10.0, (i + 1) * 60'000});
    }
    return bars;
}

struct Reading {
    bool missing;
    double fixed_sma, full_sma, series_sma, ema;
};

struct Site {
    source::PineFixedSma fixed{kLength};
    ta::SMA full{kLength};
    source::SeriesSma series;
    source::PineEma ema{kLength};

    Reading read(double x) {
        return {is_na(x), fixed.compute(x), full.compute(x), series.compute(x, kLength),
                ema.compute(x)};
    }
};

int failures = 0;

void check(const char* operation, const char* field, int bar, double got, double expected) {
    if (got == expected || (std::isnan(got) && std::isnan(expected))) return;
    std::fprintf(stderr, "FAIL %s %s at bar %d: expected %.17g, got %.17g\n",
                 operation, field, bar, expected, got);
    ++failures;
}

// I1 item 2: select five closes by walking back past the missing bar.
double expected_sma(const std::vector<Bar>& bars, int bar) {
    double sum = 0.0;
    for (int count = 0; count < kLength; --bar) {
        if (bar == kGap) continue;
        sum += bars[bar].close;
        ++count;
    }
    return sum / kLength;
}

void check_series() {
    const auto bars = invented_bars();
    Site sites[3];
    const char* names[] = {"division", "product", "exponential"};
    double previous_ema = bars.front().close;
    for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
        const Bar& bar = bars[i];
        const bool gap = i == kGap;
        // The three Pine expressions, on just this bar. All operands are finite.
        const double sources[] = {
            gap ? 1.0 / (bar.close - bar.close) : bar.close,
            gap ? 1e308 * bar.volume : bar.close,
            gap ? std::exp(100.0 * bar.volume) : bar.close,
        };
        // I1 item 3: a missing input leaves the last valid EMA available for the next step.
        if (!gap) previous_ema += (1.0 / 3.0) * (bar.close - previous_ema);
        Reading readings[3];
        for (int op = 0; op < 3; ++op) {
            // Read the Pine number once for the observers; keep the arithmetic result separate.
            const double x = source::ta_number(sources[op]);
            readings[op] = sites[op].read(x);
            const int j = i - kGap;
            if (j < -1 || (j > 12 && j != 50 && j != 200)) continue;
            const Reading& r = readings[op];
            // I1 item 1: na() and the text both report a missing value. No ordering is assumed.
            check(names[op], "na(source)", i, r.missing, gap);
            if (gap) {
                const auto text = str_tostring(x);
                if (text != "NaN") {
                    std::fprintf(stderr, "FAIL %s str.tostring at bar %d: expected NaN, got %s\n",
                                 names[op], i, text.c_str());
                    ++failures;
                }
            }
            // I1 item 2: the gap and the next four bars reach back; then the usual window fits.
            const double mean = expected_sma(bars, i);
            check(names[op], "fixed SMA", i, r.fixed_sma, mean);
            check(names[op], "full SMA", i, r.full_sma, mean);
            check(names[op], "series SMA", i, r.series_sma, mean);
            // I1 item 3: missing on the gap, then finite without starting over.
            if (gap) check(names[op], "na(EMA)", i, is_na(r.ema), true);
            else check(names[op], "EMA", i, r.ema, previous_ema);
            // I1 item 4: compare each operation with division on the very same bars.
            if (op != 0 && i >= kGap) {
                check(names[op], "na vs division", i, r.missing, readings[0].missing);
                check(names[op], "fixed SMA vs division", i, r.fixed_sma, readings[0].fixed_sma);
                check(names[op], "full SMA vs division", i, r.full_sma, readings[0].full_sma);
                check(names[op], "series SMA vs division", i, r.series_sma, readings[0].series_sma);
                check(names[op], "EMA vs division", i, r.ema, readings[0].ema);
            }
        }
    }
}
}  // namespace

int main() {
    check_series();
    return failures == 0 ? 0 : 1;
}
