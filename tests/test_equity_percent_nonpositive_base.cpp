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
            if (!std::isnan(actual) && actual == expected) return;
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
    int failures = check_curve(negative, 0.0, 0.0);
    failures += check_curve(zero, 0.0, 0.0);
    failures += check_curve(positive, (120.0 - 80.0) / 120.0 * 100.0,
                                     (100.0 - 80.0) / 100.0 * 100.0);
    failures += check_curve(rebound, (100.0 - 50.0) / 100.0 * 100.0,
                                    (200.0 - 50.0) / 200.0 * 100.0);
    // expectation corrected: 150/200 -> 80/100, because the first dip is steeper.
    const pf_equity_point_t dips[] = {
        {0, 100, 0}, {day, 20, 0}, {2 * day, 200, 0}, {3 * day, 50, 0}};
    failures += check_curve(dips, 80, 90);
    // expectation corrected: 100/200 -> 80/130, because the last recovery is steeper.
    const pf_equity_point_t rises[] = {
        {0, 100, 0}, {day, 200, 0}, {2 * day, 50, 0}, {3 * day, 130, 0}};
    failures += check_curve(rises, 75, 80.0 / 130 * 100);
    return failures == 0 ? 0 : 1;
}
