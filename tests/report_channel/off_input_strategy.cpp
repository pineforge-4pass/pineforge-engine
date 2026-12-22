#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/run_failure.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>

namespace {
namespace settings = pineforge::checked_settings;

const settings::Setting entry_bar{"Entry bar", "int", "0", {}, 0.0};
const settings::Setting enabled{"Enabled", "bool", "false"};

class OffInputStrategy final : public pineforge::source::PineStrategyHost {
public:
    OffInputStrategy() { configure_pine_strategy({}); }

    void on_source_bar(const pineforge::Bar&) override {
        if (is_enabled() && pine_bar_index() == start_bar())
            strategy_entry("arc", true);
        else if (signed_position_size() > 0)
            strategy_close("arc");
    }

    void set_checked(const std::string& key, const std::string& value) {
        settings::require(!settings_in_use(), "settings are frozen", PF_SETTINGS_UNSUPPORTED);
        for (const auto* input : {&entry_bar, &enabled}) {
            if (input->name != key) continue;
            settings::require(write_input(key, settings::validate(*input, value)),
                              "input was not installed", PF_SETTINGS_UNSUPPORTED);
            return;
        }
        throw settings::Error{PF_SETTINGS_INVALID_ARGUMENT, "unknown input key"};
    }

    std::string receipt() const {
        return "{\"version\":1,\"inputs\":["
            + settings::describe(entry_bar, settings::number(start_bar())) + ","
            + settings::describe(enabled, settings::number(is_enabled()))
            + "],\"overrides\":[]}";
    }

private:
    int start_bar() const { return get_input_int(entry_bar.name, 0); }
    bool is_enabled() const { return get_input_bool(enabled.name, false); }
};

OffInputStrategy& host(pf_strategy_t state) {
    return *static_cast<OffInputStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}
}  // namespace

extern "C" {

PF_API pf_strategy_t strategy_create(const char*) {
    try {
        return static_cast<pineforge::BacktestEngine*>(new OffInputStrategy);
    } catch (...) {
        return nullptr;
    }
}

PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}

PF_API std::uint32_t strategy_settings_api_version() { return PF_SETTINGS_API_VERSION; }

PF_API void strategy_set_input(pf_strategy_t state, const char* key, const char* value) {
    host(state).set_input(key, value);
}

PF_API int strategy_set_input_checked(pf_strategy_t state, const char* key, const char* value,
                                      char* error, std::size_t error_capacity) {
    return settings::boundary(error, error_capacity, [&] {
        settings::require(state && key && value, "null strategy, key or value");
        host(state).set_checked(key, value);
    });
}

PF_API int strategy_get_effective_settings(pf_strategy_t state, char* json, std::size_t capacity,
                                           std::size_t* required, char* error,
                                           std::size_t error_capacity) {
    if (required) *required = 0;
    return settings::boundary(error, error_capacity, [&] {
        settings::require(state, "null strategy");
        settings::receipt(host(state).receipt(), json, capacity, required);
    });
}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf,
                              int magnifier, int samples, int distribution,
                              pineforge::ReportC* out) {
    auto& strategy = host(state);
    try {
        strategy.run(bars, count, input_tf, script_tf, magnifier != 0, samples,
                     static_cast<pineforge::MagnifierDistribution>(distribution));
        strategy.fill_report(out);
    } catch (const std::exception& error) {
        pineforge::note_run_failure(strategy, "run_backtest_full", error);
    } catch (...) {
        pineforge::note_run_failure_unknown(strategy, "run_backtest_full");
    }
}

PF_API void report_free(pineforge::ReportC* out) {
    pineforge::BacktestEngine::free_report(out);
}

}  // extern "C"
