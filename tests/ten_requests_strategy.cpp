// SPDX-License-Identifier: Apache-2.0
// This script, with what a compiled module states about it:
//
//   //@version=6
//   strategy("Several symbols", overlay=true, initial_capital=1000000,
//        default_qty_type=strategy.fixed, default_qty_value=1)
//   f1 = request.security("MEM:S01", "1", close)
//   ...
//   f10 = request.security("MEM:S10", "1", close)
//   s = nz(f1) + nz(f2) + ... + nz(f10)
//   m = ta.sma(s, 50)
//   if bar_index % 1000 == 0
//       if s > m
//           strategy.entry("L", strategy.long)
//       else
//           strategy.entry("S", strategy.short)
//   if bar_index % 1000 == 500
//       strategy.close_all()
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

namespace {
namespace settings = pineforge::checked_settings;

constexpr int requests = 10;

std::string symbol(int request) {
    return std::string("MEM:S") + (request < 9 ? "0" : "") + std::to_string(request + 1);
}

class TenRequests final : public pineforge::source::PineStrategyHost {
    double closes_[requests];
    pineforge::ta::SMA mean_{50};

public:
    TenRequests() {
        for (double& close : closes_) close = std::numeric_limits<double>::quiet_NaN();
        configure_pine_strategy({});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int request = 0; request < requests; ++request)
            register_security_eval(request, symbol(request), "1", input_tf_, false, false, false);
    }

    void evaluate_security(int request, const pineforge::Bar& bar, bool) override {
        closes_[request] = bar.close;
    }

    void on_source_bar(const pineforge::Bar&) override {
        double sum = 0;
        for (const double close : closes_) sum += std::isnan(close) ? 0 : close;
        const double mean = mean_.compute(sum);
        const int step = pine_bar_index() % 1000;
        if (step == 0) strategy_entry(sum > mean ? "L" : "S", sum > mean);
        if (step == 500) strategy_close_all();
    }
};

std::string request_document() {
    std::string places;
    for (int request = 0; request < requests; ++request)
        places += std::string(request ? "," : "") + R"({"feed":"auxiliary","function":"request.security",)"
            R"("gaps":"barmerge.gaps_off","heikinashi":false,"lookahead":"barmerge.lookahead_off","symbol":")"
            + symbol(request) + R"(","timeframe":"1"})";
    return R"({"declarations":{"currency":"currency.NONE"},"requests":[)" + places + R"(],"unresolved":[],"version":1})";
}

int answer(const std::string& document, char* json, std::size_t capacity, std::size_t* required,
           char* error, std::size_t size) {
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
        *out = static_cast<pineforge::BacktestEngine*>(new TenRequests);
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

PF_API std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

PF_API int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return answer(request_document(), json, capacity, required, error, size);
}

PF_API std::uint32_t strategy_order_shapes_api_version() { return 1; }

PF_API int strategy_order_shapes_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return answer(R"({"calls":[)"
                  R"({"call":"entry","comment":"absent","context":"straight","id":"literal"},)"
                  R"({"call":"entry","comment":"absent","context":"straight","id":"literal"},)"
                  R"({"call":"close_all"}],"unmodeled":[],"version":1})", json, capacity, required, error, size);
}

PF_API std::uint32_t strategy_id_sites_api_version() { return 1; }

PF_API int strategy_id_sites_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                     std::size_t* required, char* error, std::size_t size) {
    return answer(R"({"strategy":{"ids":{"maxBytes":1}},"version":1})", json, capacity, required, error, size);
}

PF_API std::uint32_t strategy_memory_sites_api_version() { return 1; }

PF_API int strategy_memory_sites_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                         std::size_t* required, char* error, std::size_t size) {
    return answer(R"({"version":1,"recalculates":false,"lists_in_objects":false,"longest_label":1,)"
                  R"("longest_pattern":null,"session_texts_made":false,"lists":[]})",
                  json, capacity, required, error, size);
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
    auto& host = *static_cast<TenRequests*>(static_cast<pineforge::BacktestEngine*>(state));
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
