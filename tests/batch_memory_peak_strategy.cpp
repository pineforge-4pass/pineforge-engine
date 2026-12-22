// SPDX-License-Identifier: Apache-2.0
// Reads the closes of five other symbols on every bar and turns its position
// every hundred bars. The closes set the size of the order.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/run_failure.hpp>

#include <limits>
#include <string>

namespace {
namespace settings = pineforge::checked_settings;

class SymbolsStrategy final : public pineforge::source::PineStrategyHost {
    static constexpr int symbols = 5;
    double closes_[symbols]{};

public:
    SymbolsStrategy() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        pineforge::source::PineStrategyConfig config;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < symbols; ++i)
            register_security_eval(i, "TEST:S" + std::to_string(i), "5", input_tf_, false, false, false);
    }

    void evaluate_security(int symbol, const pineforge::Bar& bar, bool) override {
        closes_[symbol] = bar.close;
    }

    void on_source_bar(const pineforge::Bar&) override {
        const int bar = pine_bar_index();
        if (bar % 100 != 99) return;
        double sum = 0;
        for (const double close : closes_) sum += close;
        const double unset = std::numeric_limits<double>::quiet_NaN();
        strategy_entry("turn", bar % 200 == 99, unset, unset, 1 + static_cast<int>(sum) % 7);
    }
};
} // namespace

extern "C" {
PF_API std::uint32_t strategy_settings_api_version() { return PF_SETTINGS_API_VERSION; }

PF_API int strategy_create_checked(const char*, pf_strategy_t* out, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::require(out, "null handle");
        *out = nullptr;
        settings::require(pf_abi_version() == PF_ABI_VERSION, "incompatible runtime");
        *out = static_cast<pineforge::BacktestEngine*>(new SymbolsStrategy);
    });
}

PF_API pf_strategy_t strategy_create(const char*) {
    pf_strategy_t state = nullptr;
    strategy_create_checked(nullptr, &state, nullptr, 0);
    return state;
}

PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}

PF_API int strategy_get_effective_settings(pf_strategy_t, char* json, std::size_t capacity,
                                           std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(R"({"version":1,"inputs":[],"overrides":[]})", json, capacity, required);
    });
}

PF_API void strategy_set_input(pf_strategy_t, const char*, const char*) {}
PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}
PF_API int strategy_set_input_checked(pf_strategy_t, const char*, const char*, char*, std::size_t) {
    return PF_SETTINGS_INVALID_ARGUMENT;
}
PF_API int strategy_set_override_checked(pf_strategy_t, const char*, const char*, char*, std::size_t) {
    return PF_SETTINGS_INVALID_ARGUMENT;
}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf, int magnifier,
                              int samples, int distribution, pineforge::ReportC* report) {
    auto& host = *static_cast<SymbolsStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
    try {
        host.run(bars, count, input_tf, script_tf, magnifier != 0, samples,
                 static_cast<pineforge::MagnifierDistribution>(distribution));
        host.fill_report(report);
    } catch (const std::exception& error) {
        pineforge::note_run_failure(host, "run_backtest_full", error);
    } catch (...) {
        pineforge::note_run_failure_unknown(host, "run_backtest_full");
    }
}

PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}
} // extern "C"
