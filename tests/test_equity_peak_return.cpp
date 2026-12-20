#include <pineforge/metrics_stream.hpp>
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
        std::int64_t time = 0;
        pf_equity_point_t points[6]{};
        int count = 0;
        for (double equity : {100, 80, 90, 100, 96, 99}) {
            net_profit_sum_ = equity - initial_capital_;
            observe_lot(equity, 0.0, 0.0);
            record_equity_point(time);
            points[count++] = equity_curve_.back();
            time += 60000;
        }
        // Each change is settled. Returning to 100 recovers all 20
        // from the closed balance at 80, even across a tail edit.
        assert(max_runup_ == 20);
        assert(min_equity_ == 80);
        refold_equity_tail();
        assert(max_runup_ == 20);
        assert(min_equity_ == 80);
        assert(max_drawdown_ == 20);
        const auto sampled = equity_extremes();
        assert(summary_equity_fold_.first_pass(&sampled).max_runup == 20);
        const metrics::ArrayCurve curve(points, count);
        const auto report = metrics::compute_equity_stats(
            curve, count, 100, "UTC", 1, 1, 0, -1, count, &sampled);
        assert(report.max_equity_runup == 20);
    }
};
} // namespace

int main() {
    Curve curve;
    curve.check();
}
