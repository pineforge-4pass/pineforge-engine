#include <pineforge/metrics.hpp>
#include "equity_runup_fixture.hpp"

int main() {
    using namespace equity_runup;
    const auto check = [](double first, double middle, double last, double rise) {
        const pf_equity_point_t points[] = {
            {0, first, 0}, {minute, middle, 0}, {2 * minute, last, 0},
        };
        metrics::EquityMetricsFold fold;
        for (const auto& point : points) fold.fold(point, 0);
        const auto curve = metrics::compute_equity_stats(
            points, 3, first, "UTC", 1, 1, 0, last - first);
        require(fold.first_pass().max_runup == rise);
        require(curve.max_equity_runup == rise);
    };
    // Source: docs/pages/metrics.md, equity statistics: the trough resets on
    // each new equity peak.
    // expectation corrected: 60 -> 0, because 10 is a new peak above 0.
    check(0, -50, 10, 0);
    check(20, -50, 10, 60); // below the peak 20 the rise counts: 10 - -50
    check(9, 6, 2, 0);
    check(7, 7, 7, 0);

    // expectation corrected: 30 -> 25, because the percentage is that of the
    // largest drop: 30 below the peak 120. The same page: "pct vs the peak in
    // effect".
    const pf_equity_point_t points[] = {
        {0, 80, 0}, {minute, 56, 0}, {2 * minute, 120, 0},
        {3 * minute, 90, 0}, {4 * minute, 160, 0}, {5 * minute, 130, 0},
    };
    const auto curve = metrics::compute_equity_stats(
        points, 6, 100, "UTC", 1, 1, 0, 30);
    require(curve.max_equity_drawdown == 30);
    require(curve.max_equity_drawdown_pct == 30.0 / 120.0 * 100.0);
}
