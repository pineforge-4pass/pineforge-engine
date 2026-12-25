// SPDX-License-Identifier: Apache-2.0
// A strategy for the backtest's program and for the live one. It writes each chart bar on which it is calculated
// into the file that TEST_CHART_BARS names, one line for each, with the last whole bar of the request for the period
// in TEST_REQUEST. It trades in rounds of four chart bars: a stop above the close, a limit above the close that ends
// that trade, a sale at the market and a close of everything. With TEST_ON_CLOSE the orders at the market fill at
// the close of the bar on which they are made. PINEFORGE_TEST_RECEIPT and PINEFORGE_TEST_CONFIRMED hold what it
// declares, as a converted script does.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/run_failure.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
#include <string>

namespace {
namespace settings = pineforge::checked_settings;

std::string given(const char* name) {
    const char* text = std::getenv(name);
    return text ? text : "";
}

class SeveralDays final : public pineforge::source::PineStrategyHost {
public:
    SeveralDays() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.process_orders_on_close = !given("TEST_ON_CLOSE").empty();
        configure_pine_strategy(config);
        bars_.open(given("TEST_CHART_BARS"));
        bars_ << std::setprecision(17);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const auto period = given("TEST_REQUEST");
        if (!period.empty()) register_security_eval(0, period, input_tf_, false, false);
    }
    void evaluate_security(int, const pineforge::Bar& bar, bool whole) override {
        if (whole) requested_ = bar;
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        for (const auto& each : {bar, requested_})
            bars_ << each.timestamp << ' ' << each.open << ' ' << each.high << ' ' << each.low << ' ' << each.close
                  << ' ' << each.volume << ' ';
        bars_ << std::endl;
        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        const int turn = pine_bar_index() % 4;
        const double units = 1 + pine_bar_index() % 3;
        if (turn == 0) strategy_entry("Up", true, unset, bar.close + 1, units);
        if (turn == 1) strategy_exit("Out", "Up", bar.close + 1, unset);
        if (turn == 2) strategy_entry("Down", false, unset, unset, units);
        if (turn == 3) strategy_close_all();
    }

private:
    std::ofstream bars_;
    pineforge::Bar requested_{0, 0, 0, 0, 0, 0};
};

SeveralDays& host(pf_strategy_t state) {
    return *static_cast<SeveralDays*>(static_cast<pineforge::BacktestEngine*>(state));
}
}  // namespace

extern "C" {
PF_API pf_strategy_t strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new SeveralDays);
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

PF_API void report_free(pineforge::ReportC* report) { pineforge::BacktestEngine::free_report(report); }

PF_API std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

PF_API int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(given("PINEFORGE_TEST_RECEIPT"), json, capacity, required);
    });
}

PF_API std::uint32_t strategy_confirmed_bar_api_version() { return 1; }

PF_API int strategy_confirmed_bar_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                          std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(given("PINEFORGE_TEST_CONFIRMED"), json, capacity, required);
    });
}
}  // extern "C"
