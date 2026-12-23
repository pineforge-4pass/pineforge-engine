// SPDX-License-Identifier: Apache-2.0
// Comes above its position limit, so that an entry opens a lot with units below zero.
// Four bars on the long side, then the same four on the short side, and so on.
#include <pineforge/source/pine_strategy_host.hpp>

#include <limits>

namespace {

class AboveLimit final : public pineforge::source::PineStrategyHost {
public:
    AboveLimit() {
        pineforge::source::PineStrategyConfig config;
        config.pyramiding = 5;
        config.close_entries_rule_any = true; // a close ends the lots of its own entry
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        const bool buy = bar_index_ / 4 % 2 == 0;
        set_pine_risk_max_position_size(10);
        switch (bar_index_ % 4) {
        case 0: // Waiting entries don't count each other. Both fill on the next bar.
            strategy_entry("A", buy, buy ? 95 : 105, none, 6);
            strategy_entry("B", buy, buy ? 95 : 105, none, 6);
            break;
        case 1: // 12 are held, so this one gets 10 - 12 = -2 units.
            strategy_entry("C", buy, none, none, 5);
            break;
        case 2:
            strategy_close("C");
            break;
        case 3:
            strategy_close_all();
            break;
        }
    }
};

} // namespace

extern "C" {
PF_API void* strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new AboveLimit);
}
PF_API void strategy_free(void* state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}
PF_API void strategy_set_input(void*, const char*, const char*) {}
PF_API void strategy_set_override(void*, const char*, const char*) {}
// Retain the archive object supplying the standard stream ABI.
PF_API int native_live_units_below_zero_abi_version() { return pf_abi_version(); }
}
