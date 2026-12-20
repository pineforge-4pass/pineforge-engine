#include <pineforge/metrics_fold.hpp>

#include <iostream>

using namespace pineforge::metrics;

int main() {
    const auto check = [](double second, double cash, double percent) {
        const pf_equity_point_t points[] = {
            {0, 3, 0}, {60'000, second, 0}, {120'000, -1, 0}, {180'000, -2, 0}};
        EquityMetricsFold fold;
        EquityExtremes path;
        double low = 3, peak = 3;
        for (const auto& point : points) {
            path.settle(point.equity, 0, low, peak);
            fold.fold(point, 0);
        }
        const auto e = finalize_metrics(fold.first_pass(&path), {3, 1, 1, -5}, {}, {}, {}).equity;
        if (e.max_equity_runup == cash && e.max_equity_runup_pct == percent) return true;
        std::cerr << "FAIL 3 -> " << second << " -> -1 -> -2: cash " << e.max_equity_runup
                  << " expected " << cash << ", percent " << e.max_equity_runup_pct
                  << " expected " << percent << '\n';
        return false;
    };
    // 3, 2, -1, -2: every point is a new low. No rise, so cash and percent both stay 0.
    const bool falling = check(2, 0, 0);
    // 3, 4, -1, -2: the only rise is 4 - 3 = 1, ending at 4, so 1 / 4 * 100 = 25%.
    // Neither later low can set a new record.
    const bool earlier_rise = check(4, 1, 25);
    return falling && earlier_rise ? 0 : 1;
}
