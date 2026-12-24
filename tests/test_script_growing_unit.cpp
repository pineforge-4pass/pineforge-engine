// SPDX-License-Identifier: Apache-2.0
// A script on a symbol without a quantity step. Its book counts sizes in 0.00000001 of a unit,
// in 64 bits, and in a larger unit where an order needs the room. What it still can't count is
// named by a warning of the run (docs/pages/public-contract.md).
//
// Version 1.16.0 buys 250,000,000,000 units with 1,000,000 at a price of 0.000004 as well. The
// closed profits are the ones that it prints for the same orders of a native program.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "native_current_fixture.hpp"

#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using r4_test::near;
using r4_test::test;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Script final : source::PineStrategyHost {
    using Calls = std::function<void(Script&, int)>;

    // The margin is in percent of what a position is worth. `any` lets a close take the lots that
    // it names, not the oldest ones.
    Script(double margin, Calls send, double capital = 1'000'000, bool any = false) : calls(std::move(send)) {
        source::PineStrategyConfig config;
        config.close_entries_rule_any = any;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = margin;
        configure_pine_strategy(config);
        // Every fact of the symbol but the quantity step, so no other warning joins the two below.
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1e-7);
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
    }

    void on_source_bar(const Bar&) override { calls(*this, pine_bar_index()); }

    Calls calls;
};

// The first bar opens at minute 1. An order trades at the open of the next bar.
void play(Script& script, std::initializer_list<double> prices) {
    std::vector<Bar> bars;
    for (const double price : prices)
        bars.push_back({price, price, price, price, 1, 60000 * static_cast<std::int64_t>(bars.size() + 1)});
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    REQUIRE(script.last_error().empty());
    REQUIRE(script.script_bars_processed() == static_cast<int>(bars.size()));
}

std::string warnings(Script& script) {
    const char* text = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    return text ? text : "";
}

// No run here is told the symbol's quantity step, while an order without a size is a percentage of
// the equity. Every run says that, behind anything else it has to say.
const std::string no_step =
    "{\"args\":{\"default_qty_type\":\"percent_of_equity\"},\"code\":\"quantity_step_missing\"}]";

void whole_equity() {
    Script script(100, [](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("buy", true);
        if (bar == 2) s.strategy_close("buy");
    });
    play(script, {4e-6, 4e-6, 4e-6, 5e-6, 5e-6});
    REQUIRE(script.trade_count() == 1);
    CHECK(script.get_trade(0).qty == 2.5e11);
    near(script.get_trade(0).pnl, 250000);
    CHECK(script.live_position_size() == 0);
    CHECK(warnings(script) == "[" + no_step);
}

void two_orders_and_a_turn() {
    Script script(0, [](Script& s, int bar) {
        if (bar == 0) {
            s.strategy_entry("first", true, none, none, 6e10);
            s.strategy_entry("second", true, none, none, 6e10);
        }
        if (bar == 2) s.strategy_entry("turn", false, none, none, 1.2e11);
    });
    play(script, {4e-6, 4e-6, 4e-6, 5e-6, 5e-6});
    REQUIRE(script.trade_count() == 2);
    near(script.get_trade(0).pnl + script.get_trade(1).pnl, 120000);
    CHECK(script.live_position_size() == -1.2e11);
    CHECK(warnings(script) == "[" + no_step);
}

// "A size that is a whole number of the book's unit trades exactly as it was named"
// (docs/order-machine.md), as in version 1.16.0. 50,000,000,006 units are 5,000,000,000,600,000,000
// steps of 0.00000001. Past 2^62 a double holds every 1024th count only, and this one lies between
// two. 45,000,000,006 units are below that.
constexpr double odd = 50'000'000'006.0, below = 45'000'000'006.0;

void opened_as_named(bool buys, double units) {
    Script script(0, [&](Script& s, int bar) {
        if (bar == 0) s.strategy_order("lot", buys, units);
        if (bar == 1) s.strategy_close_all();
    });
    play(script, {8, 8, 8});
    REQUIRE(script.trade_count() == 1);
    CHECK(script.get_trade(0).qty == units);
}

void closed_as_named(bool buys) {
    Script script(0, [&](Script& s, int bar) {
        if (bar == 0) s.strategy_order("lot", buys, 6e10);
        if (bar == 1) s.strategy_close("lot", "", odd);
        if (bar == 2) s.strategy_close_all();
    });
    play(script, {8, 8, 8, 8});
    REQUIRE(script.trade_count() == 2);
    CHECK(script.get_trade(0).qty == odd);
    CHECK(script.get_trade(1).qty == 6e10 - odd);
}

// The turn takes twice as many units, and 0.00000001 has no room for those.
void turned_as_named(bool buys) {
    Script script(0, [&](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("first", buys, none, none, odd);
        if (bar == 1) s.strategy_entry("second", !buys, none, none, odd);
        if (bar == 2) s.strategy_close_all();
    });
    play(script, {8, 8, 8, 8});
    REQUIRE(script.trade_count() == 2);
    CHECK(script.get_trade(0).qty == odd);
    CHECK(script.get_trade(1).qty == odd);
}

// The money takes a size in the unit of the book, and each result on the way is a double (the same
// page): 50,000,000,006 units as 50,000,000,006.00001 in 0.00000001 and as 50,000,000,005.99999 in
// 0.0000001. Beside the first order the second has no room in the first unit and needs the other
// one. Behind it both lots count in that, so the average price is (8 + 10) / 2. The first lot's
// older size would make it 9.000000000000002.
void average_in_the_larger_unit() {
    double average = none;
    Script script(0, [&](Script& s, int bar) {
        if (bar == 0) s.strategy_order("first", true, odd);
        if (bar == 1) s.strategy_order("second", true, odd);
        if (bar == 2) average = s.position_avg_price();
    });
    play(script, {8, 8, 10, 10});
    CHECK(average == 9);
}

void stop_with_a_target(double last, double profit) {
    Script script(0, [](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("buy", true, none, none, 2.5e11);
        if (bar == 2) s.strategy_exit("exit", "buy", 5.5e-6, 3.2e-6);
    });
    play(script, {4e-6, 4e-6, 4e-6, 5e-6, last, last});
    REQUIRE(script.trade_count() == 1);
    CHECK(script.get_trade(0).qty == 2.5e11);
    near(script.get_trade(0).pnl, profit);
    CHECK(script.live_position_size() == 0);
}

// Two exits of one id name more than the book can count in 0.00000001, so each has the whole
// lot. When the script changes the first of them, the unit has grown. No size here is above the
// 1,000,000,000,000 units that a script may ask for, so nothing stops it.
void an_older_exit_of_the_whole_lot() {
    Script script(0, [](Script& s, int bar) {
        const auto exit = [&](const char* from, double units) {
            s.strategy_exit("exit", from, 1, none, none, none, none, none, {}, units);
        };
        if (bar == 0) {
            s.strategy_entry("small", true, none, none, 1);
            exit("", 2e11);
            exit("small", 2e11);
        }
        if (bar == 1) s.strategy_entry("large", true, none, none, 1e12);
        if (bar == 2) exit("small", 1);
    });
    play(script, {4e-6, 4e-6, 4e-6, 4e-6});
    CHECK(script.trade_count() == 0);
    near(script.live_position_size(), 1e12 + 1);
}

// 90,000,000,000 units are 9 * 10^18 steps of 0.00000001. The book counts up to about
// 9.22 * 10^18, and a double that large doesn't show 500 steps more or less.
void small_orders_near_the_end(bool buys) {
    Script script(0, [buys](Script& s, int bar) {
        if (bar == 0) s.strategy_order("large", buys, 9e10);
        if (bar == 1) s.strategy_order("more", buys, 0.000005);
        if (bar == 2) s.strategy_order("less", !buys, 0.000005);
        if (bar == 3) s.strategy_close_all();
    });
    play(script, {4e-6, 4e-6, 4e-6, 4e-6, 4e-6});
    REQUIRE(script.trade_count() == 3);
    near(script.get_trade(0).qty, 0.000005);
    near(script.get_trade(1).qty, 9e10);
    near(script.get_trade(2).qty, 0.000005);
    CHECK(script.live_position_size() == 0);
    CHECK(warnings(script) == "[" + no_step);
}

// An entry that is called again waits once. The book has room for 50,000,000,001 units in
// 0.00000001, and the share of another lot is cut in that unit.
void a_share_beside_a_repeated_call(bool buys) {
    Script script(0, [buys](Script& s, int bar) {
        if (bar == 1) {
            s.strategy_entry("small", buys, none, none, 1);
            s.strategy_exit("exit", "small", buys ? 5e-6 : 3e-6, none, none, none, none, 100.0 / 3);
        }
        if (bar < 2) s.strategy_entry("large", buys, buys ? 1e-6 : 9e-6, none, 5e10);
    });
    play(script, {4e-6, 4e-6, 4e-6, buys ? 5e-6 : 3e-6, 4e-6});
    REQUIRE(script.trade_count() == 1);
    CHECK(script.get_trade(0).qty == 0.33333333);
    CHECK(warnings(script) == "[" + no_step);
}

// A lot of eight decimals keeps the book in 0.00000001.
void not_counted_at_the_call() {
    Script script(0, [](Script& s, int bar) {
        if (bar == 0) s.strategy_order("small", true, 0.00123456);
        if (bar == 1) s.strategy_order("large", true, 2.5e11);
    });
    play(script, {4e-6, 4e-6, 4e-6});
    near(script.live_position_size(), 0.00123456);
    CHECK(warnings(script) == "[{\"args\":{\"function\":\"strategy.order\",\"id\":\"large\",\"time_ms\":120000},"
                              "\"code\":\"order_size_not_counted\"}," + no_step);
}

// Each of the two has room alone, the second has none beside the first. At market it is counted
// behind the orders that wait, so its call is refused. At a price it is counted alone there, and
// beside what is held when it trades.
void second_not_counted(double limit, const std::string& time) {
    Script script(0, [limit](Script& s, int bar) {
        if (bar == 0) s.strategy_order("small", true, 0.00123456);
        if (bar == 1) {
            s.strategy_order("first", true, 6e10);
            s.strategy_order("second", true, 6e10, limit);
        }
    });
    play(script, {4e-6, 4e-6, 4e-6, 4e-6});
    near(script.live_position_size(), 6e10 + 0.00123456);
    CHECK(warnings(script) == "[{\"args\":{\"function\":\"strategy.order\",\"id\":\"second\",\"time_ms\":" + time
                              + "},\"code\":\"order_size_not_counted\"}," + no_step);
}

// Both calls lack 500,000, so 1,000,000 / price units restore the money. That is cut to whole units
// of the book, and four times as many are sold (docs/order-machine.md, "The margin call").
// 100,000,000,000 units have room in 0.0000001, the 80,000,000,000 behind them in 0.00000001 again.
void margin_calls_in_two_units() {
    Script script(50, [](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("large", true, none, none, 1e11);
        if (bar == 2) s.strategy_close("large");
        if (bar == 3) s.strategy_entry("small", true, none, none, 8e10);
    }, 249'999'500'000);
    play(script, {4, 4, 3, 3, 3, 2.25, 2.25});
    REQUIRE(script.trade_count() == 3);
    CHECK(std::abs(script.get_trade(0).qty - 4 * 333333.3333333) < 1e-8);
    CHECK(std::abs(script.get_trade(2).qty - 4 * 444444.44444444) < 1e-8);
}

// The call is a close of its size on every lot, also on one that opens later (the same page). When
// the second lot opens, the unit has grown. The call lacks 20,000,000,000 at a price of 2.5.
void margin_call_of_a_later_lot() {
    Script script(50, [](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("first", true, none, none, 8e10);
        if (bar == 3) s.strategy_entry("second", true, none, none, 1e11);
    }, 200'000'000'000, true);
    play(script, {4, 4, 2.5, 0.5, 0.5, 0.5});
    REQUIRE(script.trade_count() == 2);
    CHECK(script.get_trade(0).qty == 6.4e10);
    CHECK(script.get_trade(1).qty == 6.4e10);
    near(script.live_position_size(), 1.6e10 + 3.6e10);
}
} // namespace

int main() {
    test("the whole equity at a price of 0.000004", whole_equity);
    test("two orders and a turn", two_orders_and_a_turn);
    test("a long lot of 50,000,000,006 units", [] { opened_as_named(true, odd); });
    test("a short lot of 50,000,000,006 units", [] { opened_as_named(false, odd); });
    test("a long lot of 45,000,000,006 units", [] { opened_as_named(true, below); });
    test("a short lot of 45,000,000,006 units", [] { opened_as_named(false, below); });
    test("a close of 50,000,000,006 long units", [] { closed_as_named(true); });
    test("a close of 50,000,000,006 short units", [] { closed_as_named(false); });
    test("a turn of 50,000,000,006 long units", [] { turned_as_named(true); });
    test("a turn of 50,000,000,006 short units", [] { turned_as_named(false); });
    test("the average price in the larger unit", average_in_the_larger_unit);
    test("a target", [] { stop_with_a_target(5.5e-6, 375000); });
    test("a stop", [] { stop_with_a_target(3.2e-6, -200000); });
    test("an older exit of the whole lot", an_older_exit_of_the_whole_lot);
    test("small buys and a sale near the end of the count", [] { small_orders_near_the_end(true); });
    test("small sales and a buy near the end of the count", [] { small_orders_near_the_end(false); });
    test("a share of a long lot beside a repeated call", [] { a_share_beside_a_repeated_call(true); });
    test("a share of a short lot beside a repeated call", [] { a_share_beside_a_repeated_call(false); });
    test("no room at the call", not_counted_at_the_call);
    test("no room behind an order that waits", [] { second_not_counted(none, "120000"); });
    test("no room at the fill", [] { second_not_counted(4e-6, "180000"); });
    test("a margin call in the larger unit, and one behind it", margin_calls_in_two_units);
    test("a margin call sells its size from a later lot", margin_call_of_a_later_lot);
    return r4_test::failures ? 1 : 0;
}
