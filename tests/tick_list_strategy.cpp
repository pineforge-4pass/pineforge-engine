// SPDX-License-Identifier: Apache-2.0
// Calculates at every tick of history. Each calculation takes back its last entry and
// exit and places both again, with a new name and a new comment. None of them is ever
// reached, so the run holds one position and closes no trade. With TEST_TRADES set it
// closes a trade on every bar instead, always under the same name. With TEST_HOLD set it
// places no other order than the one for its position.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/checked_settings.hpp>
#include <pineforge/run_failure.hpp>

#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>

namespace {
namespace settings = pineforge::checked_settings;

class EveryTick final : public pineforge::source::PineStrategyHost {
    static constexpr double tick = 0.00000001, far_above = 1000000;
    std::int64_t calculations_ = 0;
    bool trades_ = std::getenv("TEST_TRADES") != nullptr;
    bool holds_ = std::getenv("TEST_HOLD") != nullptr;

public:
    EveryTick() {
        pineforge::source::PineStrategyConfig config;
        config.calc_on_every_history_tick = true;
        config.varip_storage = pineforge::source::PineVaripStorage::OutsideStore;
        config.pyramiding = 2;  // room for the entry that waits
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
    }

    // The counter is meant to survive the calculations that are taken back.
    void snapshot_script_state() override {}
    void restore_script_state() override {}
    void commit_script_state() override {}

    void on_source_bar(const pineforge::Bar& bar) override {
        const double unset = std::numeric_limits<double>::quiet_NaN();
        if (calculations_ == 0) {
            // No such currency: the run's warnings keep the name, a letter outside ASCII.
            request_currency_rate("\xc3\xa9", "USD", "USD", bar.timestamp, true);
            strategy_entry("hold", true, unset, unset, 1);
        }
        if (holds_) {
            ++calculations_;
            return;
        }
        if (trades_) {
            // A bar has four prices. A trade opens at the first and closes at the third.
            const auto price = calculations_++ % 4;
            if (price == 0 && calculations_ > 1) strategy_entry("hold", true, unset, unset, 1);
            if (price == 2) strategy_close("hold");
            return;
        }
        const std::string last = std::to_string(calculations_), next = std::to_string(++calculations_);
        strategy_cancel("in " + last);
        strategy_cancel("out " + last);
        strategy_entry("in " + next, true, tick, unset, 1, "comment of the entry " + next);
        strategy_exit("out " + next, "hold", far_above, tick, unset, unset, unset, unset,
                      "comment of the exit " + next);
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
        *out = static_cast<pineforge::BacktestEngine*>(new EveryTick);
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
    auto& host = *static_cast<EveryTick*>(static_cast<pineforge::BacktestEngine*>(state));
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
