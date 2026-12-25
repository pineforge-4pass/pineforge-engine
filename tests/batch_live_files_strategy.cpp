// SPDX-License-Identifier: Apache-2.0
// Has as many orders, lots and exits at one moment as its settings allow. As many buy stops as
// the test names wait for one price and fill on one bar, and one exit covers every lot. Then as
// many sell limits wait far above the market. They are cancelled and placed again, and on the
// next bar the price falls through the stop of every exit.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/run_failure.hpp>

#include <cstdlib>
#include <limits>
#include <string>

namespace {
namespace settings = pineforge::checked_settings;

int count() {
    const char* value = std::getenv("TEST_ORDERS");
    return value ? std::atoi(value) : 0;
}

class LiveFilesStrategy final : public pineforge::source::PineStrategyHost {
    const int count_ = count();

public:
    LiveFilesStrategy() {
        configure_pine_strategy({});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    void on_source_bar(const pineforge::Bar&) override {
        // The quantity is small, so that the starting capital pays for every lot.
        const double unset = std::numeric_limits<double>::quiet_NaN(), quantity = .01;
        const int at = pine_bar_index();
        if (at == 2) {
            for (int i = 0; i < count_; ++i) strategy_entry("L" + std::to_string(i), true, unset, 105, quantity);
            strategy_exit("X", "", 2000, 90, unset, 100, 1900);
        }
        if (at == 11)
            for (int i = 0; i < count_; ++i) strategy_cancel("S" + std::to_string(i));
        if (at == 5 || at == 11)
            for (int i = 0; i < count_; ++i) strategy_entry("S" + std::to_string(i), false, 1000, unset, quantity);
    }
};

LiveFilesStrategy& host(pf_strategy_t state) {
    return *static_cast<LiveFilesStrategy*>(static_cast<pineforge::BacktestEngine*>(state));
}

int answer(const char* document, char* json, std::size_t capacity, std::size_t* required, char* error,
           std::size_t size) {
    return settings::boundary(error, size, [&] { settings::receipt(document, json, capacity, required); });
}
} // namespace

extern "C" {
PF_API std::uint32_t strategy_settings_api_version() { return PF_SETTINGS_API_VERSION; }

PF_API int strategy_create_checked(const char*, pf_strategy_t* out, char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::require(out, "null handle");
        *out = nullptr;
        settings::require(pf_abi_version() == PF_ABI_VERSION, "incompatible runtime");
        *out = static_cast<pineforge::BacktestEngine*>(new LiveFilesStrategy);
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
    return answer(R"({"version":1,"inputs":[],"overrides":[]})", json, capacity, required, error, size);
}

// The order calls above, stated as a compiled script does it. The names of the entries are made
// as the script runs, and none is longer than 8 bytes.
PF_API std::uint32_t strategy_order_shapes_api_version() { return 1; }

PF_API int strategy_order_shapes_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return answer(R"({"calls":[)"
                  R"({"call":"entry","comment":"absent","context":"repeatable","id":"dynamic"},)"
                  R"({"call":"exit","comment":"absent","context":"straight","from_entry":"global","id":"literal"},)"
                  R"({"call":"cancel","id":"dynamic"},)"
                  R"({"call":"entry","comment":"absent","context":"repeatable","id":"dynamic"}],)"
                  R"("unmodeled":[],"version":1})", json, capacity, required, error, size);
}

PF_API std::uint32_t strategy_id_sites_api_version() { return 1; }

PF_API int strategy_id_sites_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                     std::size_t* required, char* error, std::size_t size) {
    return answer(R"({"strategy":{"ids":{"maxBytes":8}},"version":1})", json, capacity, required, error, size);
}

PF_API void strategy_set_input(pf_strategy_t, const char*, const char*) {}
PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}
PF_API int strategy_set_input_checked(pf_strategy_t, const char*, const char*, char*, std::size_t) {
    return PF_SETTINGS_INVALID_ARGUMENT;
}
PF_API int strategy_set_override_checked(pf_strategy_t state, const char* key, const char* value,
                                         char* error, std::size_t size) {
    return settings::boundary(error, size, [&] {
        settings::require(std::string(key) == "max_unfilled_orders", "unknown override key");
        pineforge::source::StrategyOverrides overrides;
        overrides.max_unfilled_orders = std::stoll(value);
        host(state).set_strategy_override(overrides);
    });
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
}

PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}
} // extern "C"
