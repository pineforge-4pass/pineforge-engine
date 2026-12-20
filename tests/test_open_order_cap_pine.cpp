// SPDX-License-Identifier: Apache-2.0
// Builds with the source layer also run the setting max_unfilled_orders through a
// Pine run: the strategy override reaches the run spec, one resting order past
// the setting stops the run with the typed failure, and an unset setting keeps
// the default cap.
#include <pineforge/native_run_spec.hpp>
#include <pineforge/order_machine.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/run_failure.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "entry_amount_fixture.hpp"

namespace {
using pineforge::order_machine::kDefaultMaxUnfilledOrders;

bool fail(const std::string& what) {
    std::cerr << "FAIL: " << what << '\n';
    return false;
}

// A script that rests three buy limits far below the price on its first bar.
// A negative setting leaves the override unset.
class Resting final : public entry_amount::Host {
public:
    explicit Resting(std::int64_t setting) : Host(entry_amount::Amount::Fixed) {
        if (setting < 0) return;
        pineforge::source::StrategyOverrides overrides;
        overrides.max_unfilled_orders = setting;
        set_strategy_override(overrides);
    }

    void on_source_bar(const pineforge::Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        entry("first", true, 50);
        entry("second", true, 49);
        entry("third", true, 48);
    }
};

std::vector<pineforge::Bar> flat_bars() {
    return {entry_amount::flat(0, 100), entry_amount::flat(1, 100), entry_amount::flat(2, 100)};
}

std::string text_or_empty(const char* text) { return text ? text : ""; }

// The setting 2 reaches the run through the strategy override, and the third
// resting order stops it with the typed failure.
bool pine_run_stops_one_past_the_setting() {
    Resting script(2);
    if (script.completed(flat_bars())) return fail("a setting of 2 let three resting orders run");
    const std::string code = text_or_empty(pineforge::run_failure_code_of(script));
    const std::string args = text_or_empty(pineforge::run_failure_args_of(script));
    if (code != "max_unfilled_orders_exceeded")
        return fail("expected max_unfilled_orders_exceeded, got '" + code + "': "
                    + script.last_error());
    if (args != "{\"count\":3,\"limit\":2}") return fail("unexpected failure arguments " + args);
    return true;
}

// Unset, the run carries the default into its spec and runs as before; set to
// 3 the same orders run at the cap exactly, and only the state hash, which
// folds a set value, tells the two runs apart.
bool pine_run_unset_keeps_the_default() {
    Resting unset(-1);
    if (!unset.completed(flat_bars()))
        return fail("an unset setting stopped three resting orders: " + unset.last_error());
    const pineforge::NativeRunSpec* spec = unset.native_state().spec;
    if (!spec || spec->max_unfilled_orders != kDefaultMaxUnfilledOrders)
        return fail("an unset setting did not project the default cap");
    Resting at_cap(3);
    if (!at_cap.completed(flat_bars()))
        return fail("a setting of 3 stopped three resting orders: " + at_cap.last_error());
    if (unset.pending_order_count() != 3 || at_cap.pending_order_count() != 3)
        return fail("expected 3 resting orders in both runs, got "
                    + std::to_string(unset.pending_order_count()) + " and "
                    + std::to_string(at_cap.pending_order_count()));
    if (!unset.fills.empty() || !at_cap.fills.empty()) return fail("a resting order at 50 filled");
    if (unset.broker_state_hash_projection() == at_cap.broker_state_hash_projection())
        return fail("a set cap left the state hash unchanged");
    return true;
}

bool run(const char* name, bool (*check)()) {
    try {
        if (check()) return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << name << " threw: " << error.what() << '\n';
        return false;
    }
    std::cerr << "  in " << name << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = run("pine_run_stops_one_past_the_setting", pine_run_stops_one_past_the_setting);
    ok &= run("pine_run_unset_keeps_the_default", pine_run_unset_keeps_the_default);
    return ok ? 0 : 1;
}
