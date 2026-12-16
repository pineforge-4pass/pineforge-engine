#include <pineforge/metrics.hpp>
#include <pineforge/engine.hpp>

#include <cassert>
#include <cstdint>
#include <initializer_list>

namespace {
using namespace pineforge;

struct Curve final : BacktestEngine {
    Curve() : BacktestEngine(NativeConsumerBindTag{}) {}
    void on_bar(const Bar&) override {}

    void check() {
        active_equity_report_mode_ = ReportMode::SUMMARY_ONLY;
        initial_capital_ = max_equity_ = min_equity_ = 100;
        summary_broker_equity_prefix_[0] = summary_broker_equity_prefix_[1] = 100;
        std::int64_t time = 0;
        pf_equity_point_t points[6]{};
        int count = 0;
        for (double equity : {100, 80, 90, 100, 96, 99}) {
            net_profit_sum_ = equity - initial_capital_;
            fold_equity_extreme(equity);
            record_equity_point(time);
            points[count++] = equity_curve_.back();
            time += 60000;
        }
        // main's peak comparison; no TradingView reading
        // Returning to 100 recovers all 20 from the trough at 80.
        // Only a higher peak starts a new trough.
        assert(max_runup_ == 20);
        assert(min_equity_ == 80);
        assert(refold_summary_equity_tail());
        assert(max_runup_ == 20);
        assert(min_equity_ == 80);
        assert(max_drawdown_ == 20);
        assert(summary_equity_fold_.first_pass().max_runup == 20);
        const pf_equity_point_t* curve = points;
        const auto report = metrics::compute_equity_stats(
            curve, count, 100, "UTC", 1, 1, 0, -1);
        assert(report.max_equity_runup == 20);
    }
};
} // namespace

int main() {
    Curve curve;
    curve.check();
}
