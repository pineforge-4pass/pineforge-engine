// A 15-minute strategy whose entry condition reads
//     request.security(syminfo.tickerid, "240", ta.ema(close, 20))
// exposed through the ordinary module ABI, for the corpus driver's rows in
// scripts/test_run_strategy_security_warmup.py. Only the strategy lives here:
// symbol metadata, the trace and the report come from the linked engine.
//
// The requested value is kept the way a generated strategy keeps it: the
// requested context computes the EMA once per completed 240-minute bar, and
// the chart bar reads the last value it was given. The chart bar traces that
// value as "requested_ema", so the driver's --trace-json holds one read per
// chart bar.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/na.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>

namespace {

constexpr int kLength = 20;

class RequestedEmaStrategy final : public pineforge::source::PineStrategyHost {
public:
    RequestedEmaStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        configure_pine_strategy(config);
        set_syminfo_string("currency", "USDT");
        set_syminfo_string("basecurrency", "BTC");
    }

    // Registered at run begin, after the caller has set the symbol's session
    // and timezone, so the 240-minute grid is the symbol's.
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("240"), input_tf_, /*lookahead_on=*/false,
                               /*gaps_on=*/false);
    }

    void prepare_script_run(const pineforge::Bar*, int, bool) override {
        ema_ = pineforge::ta::EMA(kLength);
        requested_ema_ = pineforge::na<double>();
        entered_ = false;
    }

    void evaluate_security(int sec_id, const pineforge::Bar& bar, bool is_complete) override {
        if (sec_id != 0 || !is_complete) return;
        requested_ema_ = ema_.compute(bar.close);
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        trace("requested_ema", requested_ema_);
        if (entered_ || pineforge::is_na(requested_ema_) || !(bar.close > requested_ema_)) return;
        entered_ = true;
        strategy_entry("L", true, std::numeric_limits<double>::quiet_NaN(),
                       std::numeric_limits<double>::quiet_NaN(), 1.0);
    }

private:
    pineforge::ta::EMA ema_{kLength};
    double requested_ema_ = pineforge::na<double>();
    bool entered_ = false;
};

RequestedEmaStrategy& strategy(pf_strategy_t state) {
    return *static_cast<RequestedEmaStrategy*>(
        static_cast<pineforge::BacktestEngine*>(state));
}

}  // namespace

extern "C" {

PF_API pf_strategy_t strategy_create(const char*) {
    try {
        return static_cast<pineforge::BacktestEngine*>(new RequestedEmaStrategy);
    } catch (...) {
        return nullptr;
    }
}

PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}

PF_API void strategy_set_input(pf_strategy_t state, const char* key, const char* value) {
    strategy(state).set_input(key, value);
}

// The script declares no input(): the settings receipt lists none. The driver
// reads it to tell a probe's metadata keys from the script's own inputs.
PF_API std::uint32_t strategy_settings_api_version(void) { return 1; }

PF_API int strategy_get_effective_settings(pf_strategy_t, char* json, std::size_t capacity,
                                           std::size_t* required, char* error,
                                           std::size_t error_capacity) {
    static const char document[] = "{\"inputs\":[]}";
    if (error != nullptr && error_capacity != 0) error[0] = '\0';
    if (required == nullptr) return PF_SETTINGS_INVALID_ARGUMENT;
    *required = sizeof(document);
    if (json == nullptr || capacity < sizeof(document)) {
        if (json != nullptr && capacity != 0) json[0] = '\0';
        return PF_SETTINGS_BUFFER_TOO_SMALL;
    }
    std::memcpy(json, document, sizeof(document));
    return PF_SETTINGS_OK;
}

PF_API void run_backtest_full(pf_strategy_t state, pineforge::Bar* bars, int count,
                             const char* input_tf, const char* script_tf,
                             int magnifier, int samples, int distribution,
                             pineforge::ReportC* out) {
    strategy(state).run(bars, count, input_tf, script_tf, magnifier != 0, samples,
                        static_cast<pineforge::MagnifierDistribution>(distribution));
    strategy(state).fill_report(out);
}

PF_API void run_backtest(pf_strategy_t state, pineforge::Bar* bars, int count,
                        pineforge::ReportC* out) {
    run_backtest_full(state, bars, count, "15", "15", 0, 4, PF_MAGNIFIER_ENDPOINTS, out);
}

PF_API void report_free(pineforge::ReportC* out) {
    pineforge::BacktestEngine::free_report(out);
}

// Retain the archive object providing the metadata, trace and ABI-version
// exports the driver calls, as tests/entry_quantity_strategy.cpp does.
PF_API int security_range_start_driver_fixture_abi_version() { return pf_abi_version(); }

}  // extern "C"
