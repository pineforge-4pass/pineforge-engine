// SPDX-License-Identifier: Apache-2.0
// The same bars and orders four times. A program that asks for a calculation
// behind each fill has one there. A script with calculation on fills keeps its
// own count: one for all fills of one way, and none behind its closing
// calculation. A program that asks for one at each stop with fills finds the
// same as the script, and so does a program that takes over the script's whole
// spec, also that of a script that calculates at every price. Each calculation
// writes down the units it finds held. Once as a long, once as its mirror image.
//
// Red before: the script's spec asked for a calculation behind each fill and for
// no orders on the close, so the last program found 0 1 2 3 3. With one at every
// price it asked for a second one where the bar closes.
#include "native_current_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdio>
#include <vector>

using namespace r4_test;

namespace {

using Values = std::vector<double>;

// The first calculation sends three orders of one unit: one that trades
// behind it, and two limits for the way of the next bar.
struct Script final : source::PineStrategyHost {
    Values found, paid;

    explicit Script(double way, bool every_price = false) : side(way) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.calc_on_every_history_tick = every_price;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        config.process_orders_on_close = true;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void on_source_bar(const Bar&) override {
        found.push_back(side * physical_position().signed_units);
        if (found.size() != 1) return;
        strategy_order("first", side > 0, 1);
        strategy_order("near", side > 0, 1, 100 - side);
        strategy_order("far", side > 0, 1, 100 - 3 * side);
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        paid.push_back(fill.resolved_price);
    }

private:
    double side;
};

void check_found(const char* who, const Values& got, const Values& wanted) {
    CHECK(got == wanted);
    if (got == wanted) return;
    std::printf("  %s found", who);
    for (const double units : got) std::printf(" %g", units);
    std::printf("\n");
}

void same_bars(double side) {
    // The second bar goes one point on, back over both limits to -4, and ends at -2.
    const auto at = [side](double far) { return 100 + side * far; };
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, std::max(at(1), at(-4)), std::min(at(1), at(-4)), at(-2), 1, T + 60000}};

    // All trade the same three orders at the same prices.
    const Values prices{100, at(-1), at(-3)};

    const auto check_program = [&](NativeRunSpec setup, const char* who, const Values& wanted) {
        Values found, paid;
        Host program;
        program.calculation = [&](Host& host) {
            found.push_back(side * host.physical_position().signed_units);
            if (found.size() != 1) return;
            put(host, tx(side, "first"));
            for (const double far : {-1.0, -3.0}) {
                auto order = tx(side, "limit");
                order.trigger = no::Limit{at(far)};
                put(host, order);
            }
        };
        setup.event_retention = NativeEventRetention::Full; // the fills are read when the run is over
        REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
        program.run(bars, 2);
        completed(program);
        for (const auto& fill : events<no::ExecutionAppliedEvent>(program)) paid.push_back(fill.resolved_price);
        CHECK(paid == prices);
        check_found(who, found, wanted);
        // Two of them are the bars' own.
        CHECK(program.native_recalculation_count() + 2 == wanted.size());
    };
    auto asks = spec("same-bars");
    // "EachFill: once behind each fill, ... on the way, where the bar closes and
    // behind the closing calculation" (native_run_spec.hpp).
    asks.calculation = NativeCalculationTrigger::EachFill;
    check_program(asks, "behind each fill", {0, 1, 2, 3, 3});
    // "EachStopWithFills: once at each stop of the way that had fills, for all of
    // them together" and "Where the bar closes, the closing calculation is the one
    // for that stop, and none follows it" (the same comment).
    asks.calculation = NativeCalculationTrigger::EachStopWithFills;
    check_program(asks, "at each stop", {0, 3, 3});

    Script script(side);
    script.run(bars, 2, "1", "1");
    CHECK(script.last_error().empty());
    CHECK(script.paid == prices);
    // Recorded on TradingView: two fills on one way get one calculation
    // (2026-12-12), and none follows an immediate close, which trades behind the
    // closing calculation (2026-12-13). With orders processed on close the first
    // order trades there as well, so no calculation finds one unit.
    check_found("script", script.found, {0, 3, 3});
    CHECK(script.native_recalculation_count() == 1);

    const auto* own = script.native_state().spec;
    REQUIRE(own);
    check_program(*own, "with the script's spec", {0, 3, 3});

    // "With calc_on_every_history_tick, calculate at every open, extreme and close whether anything
    // traded or not" (docs/order-machine.md, rule 24). The first order trades at the opening at which
    // it is sent, both limits on the way to the farther extreme of the second bar.
    const Values at_each_price{0, 1, 1, 1, 1, 1, 3, 3};
    Script each(side, true);
    each.run(bars, 2, "1", "1");
    CHECK(each.last_error().empty());
    CHECK(each.paid == prices);
    check_found("script at every price", each.found, at_each_price);
    CHECK(each.native_recalculation_count() + 2 == at_each_price.size());
    REQUIRE(each.native_state().spec);
    check_program(*each.native_state().spec, "with that script's spec", at_each_price);
}

} // namespace

int main() {
    test("long", [] { same_bars(1); });
    test("short", [] { same_bars(-1); });
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
