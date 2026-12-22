// SPDX-License-Identifier: Apache-2.0
// Turns the position over every `hold` bars, so a test can choose the number
// of closed trades without changing the bars.
#include <pineforge/native_module.hpp>

#include <cstdint>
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
        spec.report_policy = pineforge::NativeReportPolicy::KernelRecordedAtHostMarks;
        spec.report_open_position_at_end = true;
        if (configure_native(spec).status != pineforge::NativeSetupStatus::Applied)
            throw std::logic_error("report rows setup refused");
    }

    void on_native_run_begin() override {
        bars_ = 0;
        hold_ = get_input_int64("hold", 1);
    }

    void on_native_bar(const pineforge::Bar& bar,
                       const pineforge::NativeDecisionContext&) override {
        if (bars_ % hold_ == 0) {
            const double units = bars_ == 0 ? 1. : 2.;
            const bool buy = bars_ / hold_ % 2 == 0;
            (void)submit({pineforge::native_order::Transact{buy ? units : -units}, "turn", ""});
        }
        ++bars_;
        if (!mark_native_report_point(bar.timestamp))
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
    std::int64_t bars_ = 0;
    std::int64_t hold_ = 1;
};

} // namespace

PINEFORGE_EXPORT_NATIVE_STRATEGY(ReportRowsStrategy);
