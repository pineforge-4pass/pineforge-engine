// SPDX-License-Identifier: Apache-2.0
// Per-strategy exports for the C client. The engine supplies all book reads.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <limits>
#include <string>

namespace {
class PendingExit final : public pineforge::source::PineStrategyHost {
public:
    PendingExit() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0)
            strategy_entry("L", true, none, none, 1, "long");
        if (pine_bar_index() == 1 && live_position_size() > 0) {
            // Numeric inputs require finite values. Read the distance as text.
            const double points = std::stod(get_input_string("Trail points", ""));
            strategy_exit("X", "L", none, none, points, none, none, 100, "probe");
        }
    }
};
} // namespace

extern "C" {
PF_API pf_strategy_t strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new PendingExit);
}

PF_API void strategy_free(pf_strategy_t s) {
    delete static_cast<pineforge::BacktestEngine*>(s);
}

PF_API void strategy_set_input(pf_strategy_t s, const char* key, const char* value) {
    static_cast<pineforge::BacktestEngine*>(s)->set_input(key, value);
}

PF_API void run_backtest(pf_strategy_t s, pineforge::Bar* bars, int n, pineforge::ReportC* out) {
    auto* host = static_cast<pineforge::BacktestEngine*>(s);
    host->run(bars, n);
    host->fill_report(out);
}

PF_API void report_free(pineforge::ReportC* out) {
    pineforge::BacktestEngine::free_report(out);
}
}
