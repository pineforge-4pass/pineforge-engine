// A strategy for the live runner that declares what the driver says: PINEFORGE_TEST_RECEIPT holds
// the text of its receipt, and PINEFORGE_TEST_CONFIRMED that of the receipt for confirmed bars.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/ta.hpp>

#include "../runner/json.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace settings = pineforge::checked_settings;

std::string receipt(const char* name = "PINEFORGE_TEST_RECEIPT") {
    const char* text = std::getenv(name);
    return text ? text : "";
}

bool declares(const char* name) {
    return pineforge::live::parse_json(receipt()).at("declarations").at(name).value == "true";
}

class DeclaredStrategy final : public pineforge::source::PineStrategyHost {
public:
    DeclaredStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.calc_on_order_fills = declares("calc_on_order_fills");
        config.calc_on_every_history_tick = declares("calc_on_every_history_tick");
        config.backtest_fill_limits_assumption = std::stoi(pineforge::live::parse_json(receipt())
            .at("declarations").at("backtest_fill_limits_assumption").value);
        config.initial_capital = 100000;
        // An amount of the account's money, so that a rate would show in the size.
        config.default_qty_type = static_cast<int>(pineforge::QtyType::CASH);
        config.default_qty_value = 10000;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        ++calculations_;
        ++kept_.bars;
        ++kept_.object.bars;
        kept_.closes.push_back(bar.close);
        average_ = history_advances_new_bar() ? kept_.average.compute(bar.close)
                                              : kept_.average.recompute(bar.close);
        // With "Below" the entry waits for a price that far below the close.
        const double below = get_input_double("Below", 0);
        const bool enters = bar_index_ % 4 == 1 && bar.open < requested_;
        if (enters && below > 0) strategy_entry("Long", true, bar.close - below);
        else if (enters) strategy_entry("Long", true, unset, unset, size());
        if (bar_index_ % 4 == 3) strategy_close_all();
    }

    // The close of the chart's own symbol over the period that the receipt requests.
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const auto declared = pineforge::live::parse_json(receipt());
        for (const auto& request : declared.at("requests").items)
            register_security_eval(0, request.at("timeframe").value, input_tf_, false, false);
    }
    void evaluate_security(int, const pineforge::Bar& bar, bool complete) override {
        if (complete) requested_ = bar.close;
    }
    void snapshot_script_state() override { aside_ = kept_; }
    void restore_script_state() override { kept_ = aside_; }
    void commit_script_state() override { aside_ = kept_; }

private:
    // With "Reads" the size of an entry is the sum of what the symbol's record holds under these
    // names, a text by its length and a number by itself. Without it the declared amount counts.
    // With "Counts" it is the sum of the three counters of bars, the average of two closes and an
    // eighth of the calculations.
    double size() const {
        if (get_input_bool("Counts", false))
            return kept_.bars + kept_.object.bars + static_cast<double>(kept_.closes.size())
                + average_ + calculations_ / 8.0;
        const std::string names = get_input_string("Reads", "");
        if (names.empty()) return unset;
        double sum = 0;
        std::istringstream list(names);
        for (std::string name; std::getline(list, name, ',');) {
            const double number = get_syminfo_metadata(name);
            sum += std::isnan(number) ? static_cast<double>(get_syminfo_text(name).size()) : number;
        }
        return sum;
    }

    static constexpr double unset = std::numeric_limits<double>::quiet_NaN();
    // Without a request, or before its first bar, every price is below it.
    double requested_ = std::numeric_limits<double>::infinity();
    // What the script keeps from bar to bar: a var, a field of an object, an array and an indicator.
    struct Kept {
        int bars = 0;
        struct { int bars = 0; } object;
        std::vector<double> closes;
        pineforge::ta::SMA average{2};
    } kept_, aside_;
    int calculations_ = 0;  // a varip
    double average_ = 0;
};

DeclaredStrategy* host_of(pf_strategy_t state) {
    return static_cast<DeclaredStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}

}  // namespace

extern "C" {
PF_API pf_strategy_t strategy_create(const char*) {
    try {
        return static_cast<pineforge::BacktestEngine*>(new DeclaredStrategy);
    } catch (...) {
        return nullptr;
    }
}

PF_API void strategy_free(pf_strategy_t state) { delete host_of(state); }

PF_API void strategy_set_input(pf_strategy_t state, const char* key, const char* value) {
    host_of(state)->set_input(key, value);
}

PF_API void strategy_set_override(pf_strategy_t state, const char* key, const char* value) {
    if (std::string(key) != "backtest_fill_limits_assumption") return;
    pineforge::source::StrategyOverrides overrides;
    overrides.backtest_fill_limits_assumption = std::stoi(value);
    host_of(state)->set_strategy_override(overrides);
}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf, int magnifier,
                              int samples, int distribution, pineforge::ReportC* report) {
    auto* host = host_of(state);
    host->run(bars, count, input_tf, script_tf, magnifier != 0, samples,
              static_cast<pineforge::MagnifierDistribution>(distribution));
    host->fill_report(report);
}

PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}

PF_API int strategy_declares_bar_magnifier() { return declares("use_bar_magnifier"); }

PF_API std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

PF_API int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(receipt(), json, capacity, required);
    });
}

PF_API std::uint32_t strategy_confirmed_bar_api_version() { return 1; }

PF_API int strategy_confirmed_bar_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                          std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::receipt(receipt("PINEFORGE_TEST_CONFIRMED"), json, capacity, required);
    });
}

// Keeps the object with the stream functions of the static library.
PF_API int declared_strategy_abi_version() { return pf_abi_version(); }
}
