// SPDX-License-Identifier: Apache-2.0
// Deterministic Pine strategy exercising market entries/exits, pyramiding,
// partial close, reversal, limit/stop entries, bracket and trailing exits.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "native_live_replay_observer.hpp"

#include <limits>

namespace {

class ReplayPineStrategy final : public pineforge::source::PineStrategyHost {
public:
    ReplayPineStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(pineforge::CommissionType::PERCENT);
        config.commission_value = 0.05;
        config.slippage = 1;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
        if (syminfo_.ticker == "WAITING") {
            // Two orders of one group wait from the warm-up on, where a fill of one
            // reduces the other. A third is placed again at every bar and never fills.
            if (bar_index_ == 5) {
                strategy_order("near", true, 100.0, kNaN, 110.0, "either", 2, "near");
                strategy_order("dear", true, 400.0, kNaN, 120.0, "either", 2, "dear");
            } else if (bar_index_ == 4600) {
                strategy_close_all("out");
            }
            strategy_order("again", true, 1.0, 50.0 + bar_index_ % 2);
            return;
        }
        const int phase = bar_index_ % 14;
        if (phase == 1) {
            strategy_entry("L1", true, kNaN, kNaN, 2.0, "mkt-long-1");
            strategy_exit("L1-brk", "L1", bar.close + 3.0, bar.close - 3.0,
                          kNaN, kNaN, kNaN, 100.0, "brk-exit");
        } else if (phase == 2) {
            strategy_entry("L2", true, kNaN, kNaN, 1.0, "pyr-long-2");
        } else if (phase == 4) {
            strategy_close("L1", "part-close-L1", 1.0);
        } else if (phase == 5) {
            strategy_entry("S1", false, kNaN, kNaN, 2.0, "rev-short-1");
        } else if (phase == 7) {
            strategy_entry("S2", false, bar.close + 1.0, kNaN, 1.0, "lim-short-2");
        } else if (phase == 9) {
            strategy_close_all();
        } else if (phase == 10) {
            strategy_entry("L-stop", true, kNaN, bar.close + 1.0, 1.0, "stp-long");
            strategy_exit("L-trail", "L-stop", kNaN, kNaN, 4.0, 2.0, kNaN, 100.0, "trl-exit");
        } else if (phase == 13) {
            strategy_cancel_all();
            strategy_close_all();
        }
    }
};

}  // namespace

extern "C" {

PF_API void* strategy_create(const char*) {
    try {
        return static_cast<pineforge::BacktestEngine*>(new ReplayPineStrategy);
    } catch (...) {
        return nullptr;
    }
}

PF_API void strategy_free(void* state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}

PF_API void strategy_set_input(void* state, const char* key, const char* value) {
    auto* host = dynamic_cast<ReplayPineStrategy*>(
        static_cast<pineforge::BacktestEngine*>(state));
    if (host && key && value) host->set_input(key, value);
}

PF_API void strategy_set_override(void*, const char*, const char*) {}

PF_API void run_backtest(void* state, pineforge::Bar* bars, int count,
                         pineforge::ReportC* report) {
    auto* host = dynamic_cast<ReplayPineStrategy*>(
        static_cast<pineforge::BacktestEngine*>(state));
    if (!host) return;
    host->run(bars, count);
    host->fill_report(report);
}

PF_API void run_backtest_full(void* state, pineforge::Bar* bars, int count,
                              const char* input_tf, const char* script_tf,
                              int magnifier, int samples, int distribution,
                              pineforge::ReportC* report) {
    auto* host = dynamic_cast<ReplayPineStrategy*>(
        static_cast<pineforge::BacktestEngine*>(state));
    if (!host) return;
    host->run(bars, count, input_tf ? input_tf : "", script_tf ? script_tf : "",
              magnifier != 0, samples,
              static_cast<pineforge::MagnifierDistribution>(distribution));
    host->fill_report(report);
}

PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}

PF_API int pf_replay_retain_events(void* state) {
    try {
        auto* host = dynamic_cast<pineforge::source::PineStrategyHost*>(
            static_cast<pineforge::BacktestEngine*>(state));
        if (!host) return -1;
        host->fixture_retain_all_events();
        return 0;
    } catch (...) {
        return -1;
    }
}

PF_API int pf_replay_export_fills(void* state, const char* path) {
    return pineforge::live::replay_observer::export_fills(state, path);
}

PF_API int pf_replay_step_snapshot(void* state, std::uint64_t* last_ordinal,
                                   std::int64_t* step_bar, std::int64_t* decision_floor) {
    return pineforge::live::replay_observer::step_snapshot(state, last_ordinal, step_bar,
                                                           decision_floor);
}

PF_API int pf_replay_export_order_events(
        void* state, const char* path,
        const pineforge::live::replay_observer::OrderEventStep* steps,
        std::size_t step_count, int use_steps) {
    return pineforge::live::replay_observer::export_order_events(
        state, path, steps, step_count, use_steps != 0);
}

PF_API int native_live_replay_pine_abi_version() {
    return pf_abi_version();
}

}  // extern "C"
