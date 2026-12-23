// SPDX-License-Identifier: Apache-2.0
// The three scripts in tests/data/saved_run by hand: strategies that tell what they keep
// from one calculation to the next. TEST_ORDERS chooses first.pine (nothing), market.pine
// ("market") or exits.pine ("exits"). Where TEST_CALCULATIONS names a file, every
// calculation adds a byte to it, so that a test sees how many a process made. With
// TEST_FORGETS the average has its first value again after a load.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <pineforge/save/strategy.hpp>
#include <pineforge/save/ta.hpp>

#include <cstdlib>
#include <fstream>
#include <string>

namespace saved_run_test {

std::string given(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

class Script final : public pineforge::source::PineStrategyHost {
public:
    Script() { configure_pine_strategy({}); }

    void on_source_bar(const pineforge::Bar& bar) override {
        if (!calculations.empty()) std::ofstream(calculations, std::ios::app) << '.';
        const double fast = average.compute(bar.close);
        if (bar.high > highest) highest = bar.high;
        if (cross.compute(bar.close, fast)) ++crossings;
        const bool up = over.compute(bar.close, fast), down = under.compute(bar.close, fast);
        if (orders.empty()) return;
        if (up) strategy_entry("Long", true);
        if (down) strategy_close("Long");
        if (orders == "exits") strategy_exit("Out", "Long", bar.close + 1, bar.close - 1);
    }

    bool save_script_state(pineforge::save::Writer& out) const override {
        pineforge::save::write_members(out, *this);
        return true;
    }
    bool load_script_state(pineforge::save::Reader& in) override {
        pineforge::save::read_members(in, *this);
        if (!given("TEST_FORGETS").empty()) average = pineforge::ta::EMA(9); // as if no line named it
        return true;
    }

    const std::string orders = given("TEST_ORDERS"), calculations = given("TEST_CALCULATIONS");
    pineforge::ta::EMA average{9};
    pineforge::ta::Cross cross;
    pineforge::ta::Crossover over;
    pineforge::ta::Crossunder under;
    double highest = 0;
    int crossings = 0;
};

} // namespace saved_run_test

namespace pineforge::save {

PF_SAVED(saved_run_test::Script, average, cross, over, under, highest, crossings);
PF_SAVED_NOT(saved_run_test::Script, orders, "a setting");
PF_SAVED_NOT(saved_run_test::Script, calculations, "a setting");

} // namespace pineforge::save

extern "C" {
PF_API void* strategy_create(const char*) {
    return static_cast<pineforge::BacktestEngine*>(new saved_run_test::Script);
}
PF_API void strategy_free(void* state) {
    delete static_cast<pineforge::BacktestEngine*>(state);
}
PF_API void strategy_set_input(void*, const char*, const char*) {}
PF_API void strategy_set_override(void*, const char*, const char*) {}
// Retain the archive object supplying the standard stream ABI.
PF_API int native_live_saved_run_abi_version() { return pf_abi_version(); }
}
