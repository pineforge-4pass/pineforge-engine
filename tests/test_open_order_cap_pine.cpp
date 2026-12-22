// SPDX-License-Identifier: Apache-2.0
// Builds with the source layer also run the setting max_unfilled_orders through a
// Pine run: the strategy override reaches the run spec, one resting order past
// the setting stops the run with the typed failure, and an unset setting keeps
// the default cap. The exit instructions that stand count beside the orders.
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

// A script whose calls on each bar are the row's. Every exit is a sell limit
// far above the price, so none of them fills.
class Exits final : public entry_amount::Host {
public:
    using Calls = void (*)(Exits&, int bar);

    Exits(std::int64_t setting, Calls calls) : Host(entry_amount::Amount::Fixed), calls_(calls) {
        pineforge::source::StrategyOverrides overrides;
        overrides.max_unfilled_orders = setting;
        set_strategy_override(overrides);
    }

    void exit(const std::string& id, const std::string& entry) {
        strategy_exit(id, entry, 1000, entry_amount::missing);
    }

    void on_source_bar(const pineforge::Bar&) override {
        last_bar = pine_bar_index();
        calls_(*this, last_bar);
    }

private:
    Calls calls_;
};

std::vector<pineforge::Bar> flat_bars(int count = 3) {
    std::vector<pineforge::Bar> bars;
    for (int i = 0; i < count; ++i) bars.push_back(entry_amount::flat(i, 100));
    return bars;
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

// The run must stop with the typed failure, these arguments and this text.
bool stops(Exits& script, int bars, const std::string& args, const std::string& text) {
    if (script.completed(flat_bars(bars))) return fail("exits past the setting let the run go on");
    const std::string code = text_or_empty(pineforge::run_failure_code_of(script));
    const std::string got = text_or_empty(pineforge::run_failure_args_of(script));
    if (code != "max_unfilled_orders_exceeded" || got != args || script.last_error() != text)
        return fail("stopped with '" + code + "' " + got + ": " + script.last_error());
    return true;
}

// One lot is held. The first exit has all its units and the later ones have
// none. Each counts once, so the 51st stops the run.
bool a_new_exit_name_on_every_bar_stops_one_past_the_setting() {
    Exits script(50, [](Exits& s, int bar) {
        if (bar == 0) s.entry("lot", true);
        else s.exit("exit " + std::to_string(bar), "lot");
    });
    if (!stops(script, 60, "{\"count\":51,\"limit\":50}",
               "max_unfilled_orders: placing this order would make 51 unfilled orders open in the "
               "book, more than the limit of 50; exit instructions among them: 51")) return false;
    if (script.last_bar != 51)
        return fail("expected the stop on bar 51, got bar " + std::to_string(script.last_bar));
    return true;
}

// An exit called again under its name replaces itself and keeps its place.
bool the_same_exit_name_on_every_bar_counts_once() {
    Exits script(1, [](Exits& s, int bar) {
        if (bar == 0) s.entry("lot", true);
        else s.exit("exit", "lot");
    });
    if (!script.completed(flat_bars(1000)))
        return fail("a setting of 1 stopped one exit name: " + script.last_error());
    if (script.fills.size() != 1)
        return fail("expected the entry's fill alone, got " + std::to_string(script.fills.size()));
    return true;
}

// An exit counts until its lots are gone. Every tenth bar opens a position,
// eight new exit names cover it, and the ninth bar closes it.
bool the_exits_of_a_closed_position_leave_the_count() {
    Exits script(50, [](Exits& s, int bar) {
        if (bar % 10 == 0) s.entry("lot", true);
        else if (bar % 10 == 9) s.strategy_close_all();
        else s.exit("exit " + std::to_string(bar), "lot");
    });
    if (!script.completed(flat_bars(1000)))
        return fail("exits of closed positions stopped the run: " + script.last_error());
    // 100 entries and 99 closes. The last bar's close has no bar to fill on.
    if (script.fills.size() != 199)
        return fail("expected 199 fills, got " + std::to_string(script.fills.size()));
    return true;
}

// An exit is one instruction for each entry it names: two names for each of
// two entries count four.
bool an_exit_name_counts_once_for_each_entry() {
    const auto calls = [](Exits& s, int bar) {
        for (const char* lot : {"first", "second"}) {
            if (bar == 0) s.entry(lot, true);
            else for (const char* id : {"near", "far"}) s.exit(id, lot);
        }
    };
    Exits at_cap(4, calls);
    if (!at_cap.completed(flat_bars()))
        return fail("a setting of 4 stopped four instructions: " + at_cap.last_error());
    if (at_cap.fills.size() != 2)
        return fail("expected two entry fills, got " + std::to_string(at_cap.fills.size()));
    Exits past(3, calls);
    return stops(past, 3, "{\"count\":4,\"limit\":3}",
                 "max_unfilled_orders: placing this order would make 4 unfilled orders open in the "
                 "book, more than the limit of 3; exit instructions among them: 4");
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
    ok &= run("a_new_exit_name_on_every_bar_stops_one_past_the_setting",
              a_new_exit_name_on_every_bar_stops_one_past_the_setting);
    ok &= run("the_same_exit_name_on_every_bar_counts_once",
              the_same_exit_name_on_every_bar_counts_once);
    ok &= run("the_exits_of_a_closed_position_leave_the_count",
              the_exits_of_a_closed_position_leave_the_count);
    ok &= run("an_exit_name_counts_once_for_each_entry", an_exit_name_counts_once_for_each_entry);
    return ok ? 0 : 1;
}
