#include <pineforge/source/pine_ta_length.hpp>

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>

int main() {
    constexpr double m = std::numeric_limits<double>::max();
    constexpr double inf = std::numeric_limits<double>::infinity();
    // The spacing below M is U = 2^971; t = 3U/8.
    constexpr double t = 0x1.8p969;
    struct Row {
        const char* name;
        double source;
        int length;
        double expected;
    };
    constexpr double missing = std::numeric_limits<double>::quiet_NaN();
    constexpr Row rows[] = {
        {"opposite_pair", -m, 2, 0.0},             // (M - M) / 2
        {"negative_middle", m, 3, m / 3.0},        // (M - M + M) / 3
        {"negative_first", m, 3, m / 3.0},         // (-M + M + M) / 3
        // Removing -M adds M to M before the next -M enters.
        // expectation corrected: M/3 -> na, because the removal overflows.
        {"negative_last", -m, 3, missing},
        // expectation corrected: 0 -> na, because cancellation cannot undo overflow.
        {"two_pairs", -m, 4, missing},
        // expectation corrected: -M/3 -> na, because shortening keeps the running sum.
        {"negative_prefix", m, 3, missing},
        // expectation corrected: 6/3 -> na, because eviction cannot undo overflow.
        {"rolled_out", 6, 3, missing},
        // expectation corrected: 6/5 -> na, because growing keeps the running sum.
        {"small_remainder", m, 5, missing},
        // expectation corrected: M/2 -> na, because the earlier overflow persists.
        {"below_midpoint", t, 2, missing},
        // expectation corrected: inf -> na, because the earlier overflow persists.
        {"true_overflow", t, 3, missing},
    };
    static_assert(sizeof rows / sizeof rows[0] == 10);
    pineforge::source::SeriesSma sma;
    sma.compute(m, 1);
    const Row overflow[] = {
        {"first", m, 3, pineforge::na<double>()},
        // expectation corrected: inf -> na, because M + M overflows before division.
        {"overflow_before_division", m, 2, missing},
        // expectation corrected: M/3 -> na, because cancellation cannot undo overflow.
        {"cancel_overflow", -m, 3, missing},
    };
    // On a fresh call an infinite input consumes no slot, even as the length changes.
    const Row infinities[] = {
        // derived from the rule (TradingView reading I1, 2026-12-11); the old value had no TradingView reading
        {"positive_infinity", inf, 1, -m},
        // derived from the rule (TradingView reading I1, 2026-12-11); the old value had no TradingView reading
        {"opposite_infinities", -inf, 2, 0.0},     // (M - M) / 2
        // derived from the rule (TradingView reading I1, 2026-12-11); the old value had no TradingView reading
        {"finite_after_infinities", 3, 2, -m / 2}, // (-M + 3) rounds to -M
        {"next_finite_pair", 6, 2, 4.5},
    };
    int failed = 0;
    const auto check = [&](auto& site, const auto& cases) {
        for (const Row& row : cases) {
            const double got = site.compute(row.source, row.length);
            if (got == row.expected || (std::isnan(row.expected) && std::isnan(got))) {
                std::printf("PASS %s\n", row.name);
            } else {
                std::printf("FAIL %s: got %a, expected %a\n", row.name, got, row.expected);
                ++failed;
            }
        }
    };
    check(sma, rows);
    pineforge::source::SeriesSma overflowing;
    check(overflowing, overflow);
    pineforge::source::SeriesSma finite;
    finite.compute(m, 1);
    finite.compute(-m, 2);
    check(finite, infinities);

    constexpr double half = 0x1p-53;
    constexpr double speck = std::numeric_limits<double>::denorm_min();
    pineforge::source::SeriesSma sliding;
    for (double x : {m, m, 1.0, half, speck, -m}) sliding.compute(x, 7);
    const Row slide[] = {
        // expectation corrected: (1 + 2^-52)/7 -> na, because warm-up already overflowed.
        {"rounded_above_tie", -m, 7, missing},
        // expectation corrected: 1/7 -> na, because the running sum is still out of range.
        {"next_window", m, 7, missing},
    };
    check(sliding, slide);

    pineforge::source::SeriesSma prefix;
    for (double x : {m, m, -m, -m, t, t}) prefix.compute(x, 7);
    // expectation corrected: M/7 -> na, because the first pair overflowed.
    const Row newest[] = {{"overflowing_prefix", m, 7, missing}};
    check(prefix, newest);
    return failed != 0;
}
