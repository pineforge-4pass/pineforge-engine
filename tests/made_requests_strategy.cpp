// SPDX-License-Identifier: Apache-2.0
// This script, with what a compiled module states about it. Its requests stand in a function that
// a loop calls, so the module knows none of them before the run, and the run makes 21:
//
//   //@version=6
//   strategy("Requests in a function", overlay=true, initial_capital=1000000,
//        default_qty_type=strategy.fixed, default_qty_value=1)
//   sum(string frame) =>
//       a = request.security(syminfo.tickerid, frame, close)
//       b = request.security(syminfo.tickerid, frame, close + 1)
//       ...
//       g = request.security(syminfo.tickerid, frame, close + 6)
//       nz(a) + nz(b) + nz(c) + nz(d) + nz(e) + nz(f) + nz(g)
//   s = 0.0
//   for frame in array.from("30", "45", "60")
//       s += sum(frame)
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
#include <memory>
#include <string>
#include <utility>

namespace {
namespace settings = pineforge::checked_settings;

constexpr int calls = 7; // of request.security in the function
const std::string frames[] = {"30", "45", "60"};

// What the run keeps for one request.
struct Request final : pineforge::RuntimeContextEvaluator {
    pineforge::source::PineRuntimeSecurityCursor cursor;
    const int more;
    double value = std::numeric_limits<double>::quiet_NaN();

    Request(pineforge::source::PineRuntimeSecurityCursor made, int adds) : cursor(std::move(made)), more(adds) {}
    void consume(pineforge::RuntimeContextService&, pineforge::RuntimeContextHandle,
                 const pineforge::RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const pineforge::Bar& bar, bool) { value = bar.close + more; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

class MadeRequests final : public pineforge::source::PineStrategyHost {
    pineforge::ta::SMA mean_{50};

    double sum(const std::string& frame) {
        auto& service = runtime_contexts();
        double all = 0;
        for (int call = 0; call < calls; ++call) {
            const auto request = service.get_or_create(
                {static_cast<std::uint64_t>(call + 1), frame, service.active_context()}, [&] {
                    return std::make_unique<Request>(make_runtime_security_cursor(frame, false, false, false), call);
                });
            service.advance(request, runtime_security_frontier());
            const double value = dynamic_cast<Request&>(service.published(request)).value;
            all += std::isnan(value) ? 0 : value;
        }
        return all;
    }

public:
    MadeRequests() {
        configure_pine_strategy({});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        runtime_contexts().enable_history();
    }

    void on_source_bar(const pineforge::Bar&) override {
        double all = 0;
        for (const auto& frame : frames) all += sum(frame);
        const double mean = mean_.compute(all);
        const int step = pine_bar_index() % 1000;
        if (step == 0) strategy_entry(all > mean ? "L" : "S", all > mean);
        if (step == 500) strategy_close_all();
    }
};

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
        *out = static_cast<pineforge::BacktestEngine*>(new MadeRequests);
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
    auto& host = *static_cast<MadeRequests*>(static_cast<pineforge::BacktestEngine*>(state));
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
