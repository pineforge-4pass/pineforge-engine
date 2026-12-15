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
        // Derived from rule 17 (machine play); no TradingView reading
        // The return to 100 ends the first recovery before it scores.
        // The first recovery gained 10 and the next one gained 3.
        assert(max_runup_ == 10);
        assert(min_equity_ == 96);
        assert(refold_summary_equity_tail());
        assert(max_runup_ == 10);
        assert(min_equity_ == 96);
        assert(max_drawdown_ == 20);
        assert(summary_equity_fold_.first_pass().max_runup == 10);
        const pf_equity_point_t* curve = points;
        const auto report = metrics::compute_equity_stats(
            curve, count, 100, "UTC", 1, 1, 0, -1);
        assert(report.max_equity_runup == 10);
    }
};
} // namespace

int main() {
    Curve curve;
    curve.check();
}
