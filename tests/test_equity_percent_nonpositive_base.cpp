#include <pineforge/metrics_fold.hpp>
#include <pineforge/metrics_stream.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>

namespace {
using namespace pineforge::metrics;

constexpr std::int64_t day = 86'400'000;
using Curve = pf_equity_point_t[3];

template<std::size_t N>
int check_curve(const pf_equity_point_t (&points)[N], double drawdown, double runup) {
    int failures = 0;
    const auto check = [&](const char* entry, const pf_equity_stats_t& stats) {
        const auto expect = [&](const char* field, double actual, double expected) {
            if (std::isnan(expected) ? std::isnan(actual) : actual == expected) return;
            std::cerr << entry << " starting at " << points[0].equity << ": "
                      << field << " expected " << expected << ", got " << actual << '\n';
            ++failures;
        };
        expect("drawdown percent", stats.max_equity_drawdown_pct, drawdown);
        expect("run-up percent", stats.max_equity_runup_pct, runup);
    };

    check("pointer", compute_equity_stats(points, N, 100, "UTC", 1, 1, 0, 0));
    check("pointer with observation count",
          compute_equity_stats(points, N, 100, "UTC", 1, 1, 0, 0, N - 1));
    check("array curve", compute_equity_stats(ArrayCurve(points, N), N, 100, "UTC", 1, 1, 0, 0));

    EquityMetricsFold fold;
    for (const auto& point : points)
        fold.fold(point, equity_month_key(point.time_ms, "UTC"));
    check("fold", finalize_metrics(fold.first_pass(), {100, 1, 1, 0}, {}, {}, {}).equity);
    return failures;
}

}  // namespace

int main() {
    const Curve negative{{0, -10, 0}, {day, -30, 0}, {2 * day, -20, 0}};
    const Curve zero{{0, 0, 0}, {day, -20, 0}, {2 * day, -10, 0}};
    const Curve positive{{0, 120, 0}, {day, 80, 0}, {2 * day, 100, 0}};
    const Curve rebound{{0, 100, 0}, {day, 50, 0}, {2 * day, 200, 0}};
    // Source of every value: docs/pages/metrics.md, equity statistics. The drop
    // is a part of the peak it fell from, the rise of the trough it left, the
    // trough resets on each new peak, and a base that is not positive gives none.
    const double none = std::nan("");
    // expectation corrected: 0 and 0 -> none, because both bases are negative.
    int failures = check_curve(negative, none, none);
    // expectation corrected: 0 and 0 -> none, because the peak is zero and the
    // trough negative.
    failures += check_curve(zero, none, none);
    // expectation corrected: rise 20/100 -> 20/80, because it left the trough 80.
    failures += check_curve(positive, (120.0 - 80.0) / 120.0 * 100.0,
                                     (100.0 - 80.0) / 80.0 * 100.0);
    // expectation corrected: rise 150/200 -> 0, because 200 is a new peak.
    failures += check_curve(rebound, (100.0 - 50.0) / 100.0 * 100.0, 0.0);
    // expectation corrected: drop 80/100 -> 150/200, because the percentage is
    // that of the largest drop; rise 180/200 -> 0, because 200 is a new peak.
    const pf_equity_point_t dips[] = {
        {0, 100, 0}, {day, 20, 0}, {2 * day, 200, 0}, {3 * day, 50, 0}};
    failures += check_curve(dips, 75, 0);
    // expectation corrected: rise 80/130 -> 80/50, because it left the trough 50.
    const pf_equity_point_t rises[] = {
        {0, 100, 0}, {day, 200, 0}, {2 * day, 50, 0}, {3 * day, 130, 0}};
    failures += check_curve(rises, 75, 80.0 / 50 * 100);
    return failures == 0 ? 0 : 1;
}
