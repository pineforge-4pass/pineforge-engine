// SPDX-License-Identifier: Apache-2.0
// Buys when a close is higher than the one before it and sells when one is lower.
// The input "period" names the timeframe of a request whose closes it follows.
// Without it the closes are the chart's own.
#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

class RisingCloses final : public source::PineStrategyHost {
public:
    std::string period;

    RisingCloses() { configure_pine_strategy({}); }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!period.empty()) register_security_eval(0, period, input_tf_, false, false);
    }

    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) follow(bar.close);
    }

    void on_source_bar(const Bar& bar) override {
        if (period.empty()) follow(bar.close);
        if (last_ > before_) strategy_entry("L", true);
        if (last_ < before_) strategy_close("L");
    }

private:
    void follow(double close) {
        before_ = last_;
        last_ = close;
    }

    double before_ = std::numeric_limits<double>::quiet_NaN();
    double last_ = std::numeric_limits<double>::quiet_NaN();
};

RisingCloses* host(pf_strategy_t state) {
    return static_cast<RisingCloses*>(static_cast<BacktestEngine*>(state));
}
}  // namespace

extern "C" {
pf_strategy_t strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new RisingCloses);
}

void strategy_free(pf_strategy_t state) { delete host(state); }

void strategy_set_input(pf_strategy_t state, const char* key, const char* value) {
    if (std::strcmp(key, "period") == 0) host(state)->period = value;
}

void strategy_set_override(pf_strategy_t, const char*, const char*) {}

void run_backtest_full(pf_strategy_t state, pf_bar_t* bars, int count,
                       const char* input_tf, const char* script_tf, int magnifier,
                       int samples, pf_magnifier_distribution_t distribution, pf_report_t* out) {
    std::vector<pineforge::Bar> chart;
    for (int i = 0; i < count; ++i) {
        const auto& b = bars[i];
        chart.push_back({b.open, b.high, b.low, b.close, b.volume, b.timestamp});
    }
    host(state)->run(chart.data(), count, input_tf, script_tf, magnifier != 0, samples,
                     static_cast<pineforge::MagnifierDistribution>(distribution));
    host(state)->fill_report(reinterpret_cast<pineforge::ReportC*>(out));
}

void report_free(pf_report_t* report) {
    pineforge::BacktestEngine::free_report(reinterpret_cast<pineforge::ReportC*>(report));
}
}  // extern "C"
