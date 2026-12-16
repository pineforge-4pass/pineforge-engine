#include <pineforge/math.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdio>
#include <limits>

int main() {
    constexpr double m = std::numeric_limits<double>::max();
    constexpr double part = 0x1.8p969;  // three eighths of the spacing below M
    constexpr double missing = std::numeric_limits<double>::quiet_NaN();
    struct Row {
        const char* name;
        double inputs[4];
        double totals[4];
    };
    // The oldest value leaves first. In the second row the fourth input
    // fits, but taking out -M on the next bar overflows before zero enters.
    constexpr Row rows[] = {
        {"removal", {-m, m, m, -m}, {-m, 0, m, missing}},
        {"removal before insertion", {m, -m, m, m}, {m, 0, m, m}},
        {"insertion", {0, 0, m, m}, {0, 0, m, missing}},
        // M absorbs either part alone, but the two corrections together
        // take the total out of range before M leaves.
        {"correction", {m, part, part, 0}, {m, m, missing, missing}},
    };
    int failures = 0;
    const auto check = [&](const char* row, const char* call, int bar, double got, double expected) {
        if (got == expected || (std::isnan(expected) && std::isnan(got))) return;
        std::fprintf(stderr, "%s %s bar=%d: got %a, expected %a\n", row, call, bar, got, expected);
        ++failures;
    };
    for (const auto& row : rows) {
        pineforge::ta::SMA sma(3);
        pineforge::math::Sum sum(3);
        pineforge::source::SeriesSma series_sma;
        pineforge::source::SeriesMathSum series_sum;
        for (int j = -10; j < 22; ++j) {
            const double x = j >= 0 && j < 4 ? row.inputs[j] : 0.0;
            const int length = j >= 0 && j < 12 ? 3 : 1;
            const double total = j < 0 ? 0.0 : j < 4 ? row.totals[j] : missing;
            const double fixed = j < -8 ? missing : total;
            check(row.name, "ta.sma", j, sma.compute(x), fixed / 3);
            check(row.name, "math.sum", j, sum.compute(x), fixed);
            check(row.name, "series ta.sma", j, series_sma.compute(x, length), total / length);
            check(row.name, "series math.sum", j, series_sum.compute(x, length), total);
        }
    }

    // Shortening before the first full window cannot discard a prior overflow.
    pineforge::source::SeriesMathSum warm;
    warm.compute(m, 4);
    warm.compute(m, 4);
    check("shortened warm-up", "math.sum", 2, warm.compute(3, 1), missing);

    // A replacement starts from the same pre-bar sum. Once committed, a
    // removal that overflows while shortening cannot be undone on a later bar.
    pineforge::source::SeriesMathSum changing;
    changing.compute(-m, 3);
    changing.compute(m, 3);
    changing.compute(m, 3);
    check("shrinking removal", "math.sum", 3, changing.compute(0, 1), missing);
    check("replacement", "math.sum", 3, changing.recompute(-m, 4), 0);
    check("shrinking removal", "math.sum", 3, changing.recompute(0, 1), missing);
    check("later bar", "math.sum", 4, changing.compute(4, 1), missing);

    // On a finite change of length the retained sources are replayed, so
    // the small source survives even though the old correction rounded it away.
    pineforge::source::SeriesMathSum finite;
    constexpr double tiny = 0x1p-100;
    finite.compute(0x1p100, 3);
    finite.compute(1.0, 3);
    finite.compute(tiny, 3);
    check("finite replay", "math.sum", 3, finite.compute(0.0, 2), tiny);
    return failures != 0;
}
