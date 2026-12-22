// SPDX-License-Identifier: Apache-2.0
// Reads the one-minute closes of as many other symbols as the test names. When
// the test asks for it, it also adds to a list of its own until no memory is left.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/run_failure.hpp>

#include <array>
#include <cstdlib>
#include <limits>
#include <list>
#include <string>
#include <vector>

namespace {
namespace settings = pineforge::checked_settings;

std::string given(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

class MemoryStrategy final : public pineforge::source::PineStrategyHost {
    std::vector<double> closes_;
    std::list<std::array<double, 16>> list_; // small blocks, so that nothing is left at the end
    const std::string fills_ = given("TEST_FILL_MEMORY");
    const int step_ = given("TEST_TRADE_STEP").empty() ? 4 : std::stoi(given("TEST_TRADE_STEP"));

    void fill() { for (;;) list_.emplace_back(); }
    void fill_without_throwing() noexcept { fill(); }

public:
    MemoryStrategy() {
        configure_pine_strategy({});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        const auto symbols = given("TEST_OTHER_SYMBOLS");
        if (!symbols.empty()) closes_.resize(std::stoul(symbols));
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < closes_.size(); ++i)
            register_security_eval(static_cast<int>(i), "TEST:S" + std::to_string(i), "1", input_tf_,
                                   false, false, false);
    }

    void evaluate_security(int id, const pineforge::Bar& bar, bool complete) override {
        if (complete) closes_.at(static_cast<std::size_t>(id)) = bar.close;
    }

    void on_source_bar(const pineforge::Bar&) override {
        if (pine_bar_index() == 5) {
            if (fills_ == "throws") fill();
            if (fills_ == "noexcept") fill_without_throwing();
        }
        // Every requested close is in the size of a trade.
        double quantity = 1;
        for (const double close : closes_) quantity += close;
        const double unset = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() % step_ == 1) strategy_entry("all", true, unset, unset, quantity);
        if (pine_bar_index() % step_ == 3) strategy_close_all();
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
        *out = static_cast<pineforge::BacktestEngine*>(new MemoryStrategy);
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

// The document about the lists of a script, when the test asks for it: one list of numbers.
PF_API std::uint32_t strategy_memory_sites_api_version() { return given("TEST_LISTS").empty() ? 0 : 1; }

PF_API int strategy_memory_sites_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(R"({"version":1,"recalculates":false,"lists_in_objects":false,)"
                          R"("longest_label":null,"longest_pattern":null,"session_texts_made":true,)"
                          R"("lists":[{"bytes":8,"text":false,"var":true,"history":0}]})",
                          json, capacity, required);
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
    auto& host = *static_cast<MemoryStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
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
