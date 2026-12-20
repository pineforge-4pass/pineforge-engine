#include <pineforge/metrics_fold.hpp>

#include <exception>
#include <iostream>

using namespace pineforge::metrics;

namespace {

bool check(const char* name, double second, double third, double cash, double percent) {
    const pf_equity_point_t points[] = {
        {0, 3, 0}, {60'000, second, 0}, {120'000, third, 0}, {180'000, third + 2, 0}};
    try {
        EquityMetricsFold fold;
        EquityExtremes path;
        double low = 3, peak = 3;
        for (const auto& point : points) {
            path.settle(point.equity, 0, low, peak);
            fold.fold(point, 0);
        }
        const auto e = finalize_metrics(fold.first_pass(&path), {3, 1, 1, -5}, {}, {}, {}).equity;
        if (e.max_equity_runup == cash && e.max_equity_runup_pct == percent) return true;
        std::cerr << "FAIL " << name << ": cash " << e.max_equity_runup << " expected " << cash
                  << ", percent " << e.max_equity_runup_pct << " expected " << percent << '\n';
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
    }
    return false;
}

bool check_fall(const char* name, double first, double second, double third, double fourth,
                double cash, double percent) {
    const pf_equity_point_t points[] = {
        {0, first, 0}, {60'000, second, 0}, {120'000, third, 0}, {180'000, fourth, 0}};
    try {
        EquityMetricsFold fold;
        EquityExtremes path;
        double low = first, peak = first;
        for (const auto& point : points) {
            path.settle(point.equity, 0, low, peak);
            fold.fold(point, 0);
        }
        const auto e = finalize_metrics(fold.first_pass(&path), {3, 1, 1, -5}, {}, {}, {}).equity;
        if (e.max_equity_drawdown == cash && e.max_equity_drawdown_pct == percent) return true;
        std::cerr << "FAIL " << name << ": cash " << e.max_equity_drawdown << " expected " << cash
                  << ", percent " << e.max_equity_drawdown_pct << " expected " << percent << '\n';
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << name << ": " << error.what() << '\n';
    }
    return false;
}

}  // namespace

int main() {
    // Follows the rule; no measured case.
    // 3, -1, 0, 2: the rise from -1 ends at exactly 0 and sets no percentage.
    // The later rise from -1 to 2 is 3 / 2 * 100 = 150%.
    const bool zero = check("rise to exactly 0", -1, 0, 3, 150);
    // Follows the rule; no measured case.
    // 3, -6, -4, -2: both rises end below zero, so their percentages are
    // negative and the largest percentage stays 0, as before.
    const bool below = check("rise to a high below 0", -6, -4, 4, 0);
    // Follows the rule; no measured case.
    // 3, -10, 1e-308, 2: the rise from -10 to 1e-308 overflows its percentage
    // and sets none. The later rise from -10 to 2 is 12 / 2 * 100 = 600%.
    const bool overflow = check("rise to a high near 0", -10, 1e-308, 12, 600);
    // Follows the rule; no measured case.
    // 1e-308, -10, 5, 4: the fall from 1e-308 to -10 overflows its percentage
    // and sets none. The later fall from 5 to 4 is 1 / 5 * 100 = 20%.
    const bool fall = check_fall("fall from a peak near 0", 1e-308, -10, 5, 4, 10, 20);
    // Follows the measured rule: a rise that starts at exactly 0 reads 100%,
    // because the base is the equity at the top of the rise.
    // 3, 0, 2, 4: the rise from 0 to 4 is 4 / 4 * 100 = 100%.
    const bool from_zero = check("rise from exactly 0", 0, 2, 4, 100);
    return zero && below && overflow && fall && from_zero ? 0 : 1;
}
