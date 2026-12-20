#include <pineforge/metrics.hpp>
#include "equity_runup_fixture.hpp"

int main() {
    using namespace equity_runup;
    const auto check = [](double first, double middle, double last, double low) {
        const pf_equity_point_t points[] = {
            {0, first, 0}, {minute, middle, 0}, {2 * minute, last, 0},
        };
        metrics::EquityMetricsFold fold;
        for (const auto& point : points) fold.fold(point, 0);
        const auto curve = metrics::compute_equity_stats(
            points, 3, first, "UTC", 1, 1, 0, last - first);
        const double rise = last - low;
        require(fold.first_pass().max_runup == rise);
        require(curve.max_equity_runup == rise);
    };
    check(0, -50, 10, -50);
    check(9, 6, 2, 2);
    check(7, 7, 7, 7);

    // expectation corrected: 25 -> 30, because each drop competes as a
    // fraction of its own peak: 24/80 beats both 30/120 and 30/160.
    const pf_equity_point_t points[] = {
        {0, 80, 0}, {minute, 56, 0}, {2 * minute, 120, 0},
        {3 * minute, 90, 0}, {4 * minute, 160, 0}, {5 * minute, 130, 0},
    };
    const auto curve = metrics::compute_equity_stats(
        points, 6, 100, "UTC", 1, 1, 0, 30);
    require(curve.max_equity_drawdown == 30);
    require(curve.max_equity_drawdown_pct == 24.0 / 80.0 * 100.0);
}
