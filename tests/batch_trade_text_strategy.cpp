// SPDX-License-Identifier: Apache-2.0
// Buys on every second bar and sells on the bar after it, each time with a comment of its own.
// It says that it never reads its closed trades, so with a report sink the engine drops their rows.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/run_failure.hpp>

#include <limits>
#include <string>

namespace {
class TradeTextStrategy final : public pineforge::source::PineStrategyHost {
public:
    TradeTextStrategy() {
        set_trade_history_streamable(true);
        configure_pine_strategy(pineforge::source::PineStrategyConfig{});
    }

    void on_source_bar(const pineforge::Bar&) override {
        const double unset = std::numeric_limits<double>::quiet_NaN();
        const int bar = pine_bar_index();
        // The first trade has no comment for its entry.
        if (bar % 2 == 0)
            strategy_entry("L", true, unset, unset, 1, bar ? "in " + std::to_string(bar) : std::string());
        else strategy_close("L", "\"out\" \xc3\xa9 \\ " + std::to_string(bar));
    }
};

TradeTextStrategy& host(pf_strategy_t state) {
    return *static_cast<TradeTextStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}
} // namespace

extern "C" {
PF_API int strategy_reads_trade_history() { return 0; }

PF_API pf_strategy_t strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new TradeTextStrategy);
}

PF_API void strategy_free(pf_strategy_t state) { delete &host(state); }

PF_API void strategy_set_input(pf_strategy_t, const char*, const char*) {}

PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf, int magnifier,
                              int samples, int distribution, pineforge::ReportC* report) {
    try {
        host(state).run(bars, count, input_tf, script_tf, magnifier != 0, samples,
                        static_cast<pineforge::MagnifierDistribution>(distribution));
        host(state).fill_report(report);
    } catch (const std::exception& error) {
        pineforge::note_run_failure(host(state), "run_backtest_full", error);
    } catch (...) {
        pineforge::note_run_failure_unknown(host(state), "run_backtest_full");
    }
}

PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}
} // extern "C"
