// SPDX-License-Identifier: Apache-2.0
// Turns the position over every `hold` bars, so a test can choose the number
// of closed trades without changing the bars. With TEST_OPEN_COUNTS set the
// engine's totals count the position that is still open at the end, too. With
// TEST_OTHER_PROFIT set it gives each closed trade another profit than the
// account has booked.
#include <pineforge/native_module.hpp>

#include <cstdint>
#include <cstdlib>
#include <stdexcept>

namespace {

class ReportRowsStrategy : public pineforge::NativeStrategyHost {
public:
    ReportRowsStrategy() {
        pineforge::NativeRunSpec spec;
        spec.identity = {"report-rows", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.ticker = "ROWS";
        spec.tickerid = "TEST:ROWS";
        spec.timezone = spec.chart_timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 100000.;
        spec.point_value = spec.account_fx = 1.;
        spec.price_tick = .01;
        // The tape leaves minutes out.
        spec.slot_label_policy = pineforge::NativeSlotLabelPolicy::FeedTolerant;
        spec.report_policy = open_counts_ ? pineforge::NativeReportPolicy::KernelRecorded
                                          : pineforge::NativeReportPolicy::KernelRecordedAtHostMarks;
        spec.report_open_position_at_end = true; // for the first of the two only
        if (configure_native(spec).status != pineforge::NativeSetupStatus::Applied)
            throw std::logic_error("report rows setup refused");
    }

    void on_native_run_begin() override {
        bars_ = 0;
        hold_ = get_input_int64("hold", 1);
        other_profit_ = std::getenv("TEST_OTHER_PROFIT") != nullptr;
    }

    void on_native_applied(const pineforge::native_order::ExecutionAppliedEvent& event,
                           const pineforge::NativeDecisionContext&) override {
        if (other_profit_ && event.closed_trade_count)
            trades_.modify(event.first_trade_index, [](pineforge::Trade& trade) { trade.pnl += 1; });
    }

    void on_native_bar(const pineforge::Bar& bar,
                       const pineforge::NativeDecisionContext&) override {
        if (bars_ % hold_ == 0) {
            const double units = bars_ == 0 ? 1. : 2.;
            const bool buy = bars_ / hold_ % 2 == 0;
            (void)submit({pineforge::native_order::Transact{buy ? units : -units}, "turn", ""});
        }
        ++bars_;
        if (!open_counts_ && !mark_native_report_point(bar.timestamp))
            throw std::logic_error("report rows mark refused");
    }

protected:
    void hash_host_extension(pineforge::BrokerStateHashSink& sink) const override {
        pineforge::BacktestEngine::hash_host_extension(sink);
        sink.s("report-rows/v1");
        sink.i(bars_);
        sink.i(hold_);
    }

private:
    bool open_counts_ = std::getenv("TEST_OPEN_COUNTS") != nullptr;
    std::int64_t bars_ = 0;
    std::int64_t hold_ = 1;
    bool other_profit_ = false;
};

} // namespace

PINEFORGE_EXPORT_NATIVE_STRATEGY(ReportRowsStrategy);
