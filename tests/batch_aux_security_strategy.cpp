// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/map.hpp>
#include <pineforge/matrix.hpp>
#include <pineforge/run_failure.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>

namespace {
namespace settings = pineforge::checked_settings;

class AuxStrategy final : public pineforge::source::PineStrategyHost {
    double requested_close_ = 0;

    // Makes a list of the kind and size that the driver names. Generated code asks for the
    // room of an array like this.
    void fill(const std::string& kind, int size) const {
        if (kind == "matrix_elements") {
            (void)pineforge::NumericMatrix::new_(1, size);
        } else if (kind == "map_pairs") {
            auto pairs = pineforge::PineMap<int, int>::new_();
            for (int i = 0; i < size; ++i) (void)pairs.put(i, i);
        } else if (const auto most = array_elements_limit(); static_cast<std::size_t>(size) > most) {
            const auto text = "Array is too large. Maximum size is " + std::to_string(most) + ".";
            pineforge::pine_limit_stop("array_elements", static_cast<std::int64_t>(most), text.c_str());
        }
    }

public:
    AuxStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.process_orders_on_close = std::getenv("TEST_FILL_ON_CLOSE") != nullptr;
        configure_pine_strategy(config);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1", input_tf_, false, false);
    }

    void evaluate_security(int, const pineforge::Bar& bar, bool complete) override {
        if (complete) requested_close_ = bar.close;
    }

    void on_source_bar(const pineforge::Bar&) override {
        if (const char* kind = std::getenv("TEST_LIST"); kind && pine_bar_index() == 1)
            fill(kind, std::atoi(std::getenv("TEST_LIST_SIZE")));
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

// The driver binds feed metadata against the module's declared inputs. The report of a run
// over a range names all of these settings, so the receipt has them, as a compiled script's has.
PF_API int strategy_get_effective_settings(pf_strategy_t state, char* json, std::size_t capacity,
                                           std::size_t* required, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        const auto& host = *static_cast<AuxStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
        const settings::Setting run[] = {
            {"initial_capital", "float", "1000000"}, {"commission_value", "float", "0"},
            {"default_qty_value", "float", "1"}, {"pyramiding", "int", "1"}, {"slippage", "int", "0"},
            {"process_orders_on_close", "bool", std::getenv("TEST_FILL_ON_CLOSE") ? "true" : "false"},
            {"calc_on_order_fills", "bool", "false"}, {"close_entries_rule", "string", "FIFO"},
            {"default_qty_type", "string", "fixed"}, {"commission_type", "string", "percent"}};
        std::string rows;
        for (const auto& setting : run)
            rows += (rows.empty() ? "" : ",") + settings::describe(setting, setting.default_value);
        settings::receipt("{\"version\":1," + host.list_limits_receipt()
                              + R"("inputs":[],"overrides":[)" + rows + "]}", json, capacity, required);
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
