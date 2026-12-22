// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/run_failure.hpp>

#include <cstdlib>
#include <limits>

namespace {
namespace settings = pineforge::checked_settings;

class AuxStrategy final : public pineforge::source::PineStrategyHost {
    double requested_close_ = 0;

public:
    AuxStrategy() { configure_pine_strategy({}); }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1", input_tf_, false, false);
    }

    void evaluate_security(int, const pineforge::Bar& bar, bool complete) override {
        if (complete) requested_close_ = bar.close;
    }

    void on_source_bar(const pineforge::Bar&) override {
        const double unset = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 1 && requested_close_ > 0)
            strategy_entry("aux", true, unset, unset, requested_close_);
        if (pine_bar_index() == 3) strategy_close_all();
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
        *out = static_cast<pineforge::BacktestEngine*>(new AuxStrategy);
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

// The driver binds feed metadata against the module's declared inputs.
PF_API int strategy_get_effective_settings(pf_strategy_t, char* json, std::size_t capacity,
                                           std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(R"({"version":1,"inputs":[],"overrides":[]})", json, capacity, required);
    });
}

// The driver decides whether this module stands for a declaring script.
PF_API int strategy_declares_bar_magnifier() { return std::getenv("TEST_DECLARES_MAGNIFIER") ? 1 : 0; }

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
    auto& host = *static_cast<AuxStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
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
