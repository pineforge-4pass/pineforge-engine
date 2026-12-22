// SPDX-License-Identifier: Apache-2.0
// Turns its position at every TEST_TRADE_STEP-th bar until TEST_TRADES trades
// are closed: the first turn opens, each later one closes a trade and opens the
// next. Built as a native module, and as a converted Pine strategy.
#if TEST_PINE_MODULE
#include <pineforge/source/pine_strategy_host.hpp>
#else
#include <pineforge/native_module.hpp>
#endif

#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>

namespace {

std::int64_t given(const char* name, std::int64_t otherwise) {
    const char* value = std::getenv(name);
    return value ? std::stoll(value) : otherwise;
}

class Turns {
    const std::int64_t step_ = given("TEST_TRADE_STEP", 4);
    const std::int64_t trades_ = given("TEST_TRADES", std::numeric_limits<std::int64_t>::max());

public:
    bool at(std::int64_t bar) const { return bar % step_ == 0 && bar / step_ <= trades_; }
    bool to_long(std::int64_t bar) const { return bar / step_ % 2 == 0; }
};

#if TEST_PINE_MODULE
class LiveMemoryStrategy final : public pineforge::source::PineStrategyHost {
    Turns turns_;

public:
    LiveMemoryStrategy() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.default_qty_value = 1;
        configure_pine_strategy(config);
    }
    void on_source_bar(const pineforge::Bar&) override {
        const auto bar = pine_bar_index();
        if (turns_.at(bar)) strategy_entry("turn", turns_.to_long(bar));
    }
};
#else
class LiveMemoryStrategy : public pineforge::NativeStrategyHost {
    Turns turns_;
    std::int64_t bars_ = 0;

    void on_native_run_begin() override { bars_ = 0; }
    void on_native_bar(const pineforge::Bar& bar, const pineforge::NativeDecisionContext&) override {
        if (turns_.at(bars_)) {
            const double units = bars_ ? 2.0 : 1.0;
            submit_market({pineforge::order_action::Transact{turns_.to_long(bars_) ? units : -units}, "turn", ""});
        }
        ++bars_;
        update_equity_extremes();
        record_equity_point(bar.timestamp);
    }
};
#endif

} // namespace

#if TEST_PINE_MODULE
extern "C" {
PF_API pf_strategy_t strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new LiveMemoryStrategy);
}
PF_API void strategy_free(pf_strategy_t state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}
PF_API void strategy_set_input(pf_strategy_t, const char*, const char*) {}
PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}
PF_API void report_free(pineforge::ReportC* report) {
    pineforge::BacktestEngine::free_report(report);
}
} // extern "C"
#else
PINEFORGE_EXPORT_NATIVE_STRATEGY(LiveMemoryStrategy);
#endif
