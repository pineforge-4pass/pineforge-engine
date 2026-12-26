// SPDX-License-Identifier: Apache-2.0
// Long above 100 with a stop at 95, as a converted script has it: the entry fills at the next bar's open, and the exit
// is said anew on every bar.
#include <pineforge/source/pine_strategy_host.hpp>

#include <limits>

namespace {

class LongWithStop final : public pineforge::source::PineStrategyHost {
public:
    LongWithStop() { configure_pine_strategy(pineforge::source::PineStrategyConfig{}); }

    void on_source_bar(const pineforge::Bar& bar) override {
        if (bar.close > 100) strategy_entry("Long", true);
        strategy_exit("Stop", "Long", std::numeric_limits<double>::quiet_NaN(), 95);
    }
    // It keeps nothing of its own from bar to bar.
    bool save_script_state(pineforge::save::Writer&) const override { return true; }
    bool load_script_state(pineforge::save::Reader&) override { return true; }
};

} // namespace

extern "C" {
PF_API void* strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new LongWithStop);
}
PF_API void strategy_free(void* state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}
PF_API void strategy_set_input(void*, const char*, const char*) {}
PF_API void strategy_set_override(void*, const char*, const char*) {}
// Retain the archive object supplying the standard stream ABI.
PF_API int native_live_price_of_zero_abi_version() { return pf_abi_version(); }
}
