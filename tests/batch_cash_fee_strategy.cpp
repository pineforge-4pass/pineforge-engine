// SPDX-License-Identifier: Apache-2.0
// One closed trade of two units under a cash fee per order or per unit.
// A chart of ten bars closes a second trade, of a hundred units.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/report_sink.h>
#include <pineforge/run_failure.hpp>

#include <cstdlib>
#include <cstring>
#include <limits>

namespace {
class CashFeeStrategy final : public pineforge::source::PineStrategyHost {
public:
    pineforge::CommissionType kind = pineforge::CommissionType::CASH_PER_ORDER;
    double fee = 0;

    CashFeeStrategy() { charge(); }

    void charge() {
        pineforge::source::PineStrategyConfig config;
        config.commission_type = static_cast<int>(kind);
        config.commission_value = fee;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar&) override {
        const double unset = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 1) strategy_entry("long", true, unset, unset, 2);
        if (pine_bar_index() == 3) strategy_close_all();
        if (pine_bar_index() == 6) strategy_entry("long", true, unset, unset, 100);
        if (pine_bar_index() == 8) strategy_close_all();
    }
};

CashFeeStrategy& host(pf_strategy_t state) {
    return *static_cast<CashFeeStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}
} // namespace

extern "C" {
PF_API pf_strategy_t strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new CashFeeStrategy);
}

PF_API void strategy_free(pf_strategy_t state) { delete &host(state); }

PF_API void strategy_set_input(pf_strategy_t, const char*, const char*) {}

PF_API void strategy_set_override(pf_strategy_t state, const char* key, const char* value) {
    auto& strategy = host(state);
    if (!std::strcmp(key, "commission_value")) strategy.fee = std::strtod(value, nullptr);
    if (!std::strcmp(key, "commission_type") && !std::strcmp(value, "cash_per_contract"))
        strategy.kind = pineforge::CommissionType::CASH_PER_CONTRACT;
    strategy.charge();
}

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
    // The driver damages a finished sink here, before the program reads it back.
    const char* command = std::getenv("TEST_AFTER_REPORT");
    if (command && std::system(command)) std::abort();
}

PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}

#ifdef TEST_LINES_ONLY
// In place of the engine's own: a library from before there was a result file takes the text form only.
PF_API int strategy_set_report_sink_v1(pf_strategy_t state, const pf_report_sink_v1* sink) {
    return sink->version == 1 ? static_cast<pineforge::BacktestEngine*>(state)->set_report_sink_v1(sink) : -1;
}

PF_API int strategy_set_report_sink_fd_v1(pf_strategy_t state, const pf_report_sink_fd_v1* sink) {
    return sink->version == 1 ? static_cast<pineforge::BacktestEngine*>(state)->set_report_sink_fd_v1(sink) : -1;
}
#endif
} // extern "C"
