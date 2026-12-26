// SPDX-License-Identifier: Apache-2.0
// A size is cut to whole steps of the symbol's smallest quantity. If less than one step was asked for, an entry or a
// plain order of a script opens nothing. The run says so in one warning: how many there were and, of the first one, its
// chart bar, what its size came to and the smallest quantity. It changes no trade.
//
// The prices and sizes are made up. The symbol trades whole units, a point is worth 1 and nobody takes a fee, so each
// row can be worked out by hand.
#include <pineforge/checked_settings.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "native_current_fixture.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using r4_test::test;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;

struct Script final : source::PineStrategyHost {
    using Calls = std::function<void(Script&, int)>;
    using Change = std::function<void(source::PineStrategyConfig&)>;

    // With `every` it calculates at every trade of a live bar and once more at the end of the bar.
    explicit Script(Calls send, const Change& change = {}, bool every = false)
        : every_trade(every), calls(std::move(send)) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        if (change) change(config);
        configure_pine_strategy(config);
        // Every fact of the symbol, so no other warning joins the one below.
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        ++calculations;
        calls(*this, pine_bar_index());
    }

    void buy(const char* id, double units) { strategy_entry(id, true, none, none, units); }
    void sell(const char* id, double units) { strategy_entry(id, false, none, none, units); }

    const bool every_trade;
    Calls calls;
    int calculations = 0;
};
} // namespace

// What a converted script says of itself: whether it calculates at every trade.
extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t handle, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        const auto* script = dynamic_cast<Script*>(static_cast<pineforge::BacktestEngine*>(handle));
        const std::string every = script && script->every_trade ? "true" : "false";
        pineforge::checked_settings::receipt("{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every
            + ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}", json, capacity, required);
    });
}

namespace {
std::string warnings(Script& script) {
    const char* text = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    return text ? text : "";
}

const std::string silent = "[]";

// What the run says of so many entries. The first one belongs to the bar that opens at this minute.
std::string small(int entries, int at, const std::string& quantity, const std::string& smallest = "1") {
    return "[{\"args\":{\"entries\":" + std::to_string(entries)
        + ",\"hint\":\"The size of these entries came to less than the smallest quantity of the symbol, so they opened"
          " nothing: use a larger size, more initial_capital or a symbol that trades in smaller quantities.\""
          ",\"quantity\":" + quantity + ",\"smallest_quantity\":" + smallest
        + ",\"time_ms\":" + std::to_string(at * minute) + "},\"code\":\"entries_below_smallest_quantity\"}]";
}

// Bars of one price each. The first opens at minute 1, and an order at market trades at the open of the bar behind its
// call.
void play(Script& script, std::initializer_list<double> prices) {
    std::vector<Bar> bars;
    for (const double price : prices)
        bars.push_back({price, price, price, price, 1, minute * static_cast<std::int64_t>(bars.size() + 1)});
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    REQUIRE(script.last_error().empty());
    REQUIRE(script.script_bars_processed() == static_cast<int>(bars.size()));
}

// `held` and `closed`: the position and the number of closed trades at the end.
void row(std::initializer_list<double> prices, double held, int closed, const std::string& says, Script::Calls calls,
         const Script::Change& change = {}) {
    Script script(std::move(calls), change);
    play(script, prices);
    CHECK(script.live_position_size() == held);
    CHECK(script.trade_count() == closed);
    CHECK(warnings(script) == says);
}

Script::Change sized(QtyType kind, double value) {
    return [=](source::PineStrategyConfig& config) {
        config.default_qty_type = static_cast<int>(kind);
        config.default_qty_value = value;
    };
}

// ---- What is counted ----

// All of the 1,000 buys a fifth of a unit at 5,000, and half of it a tenth.
void money_that_buys_no_unit() {
    const auto all = sized(QtyType::PERCENT_OF_EQUITY, 100), half = sized(QtyType::CASH, 500);
    for (const bool buys : {true, false}) {
        const auto entry = [=](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("A", buys);
        };
        const auto order = [=](Script& s, int bar) {
            if (bar == 0) s.strategy_order("A", buys, none);
        };
        row({5000, 5000}, 0, 0, small(1, 1, "0.2"), entry, all);
        row({5000, 5000}, 0, 0, small(1, 1, "0.2"), order, all);
        row({5000, 5000}, 0, 0, small(1, 1, "0.1"), entry, half);
        row({5000, 5000}, 0, 0, small(1, 1, "0.1"), order, half);
    }
}

// The script has worked out the size by itself.
void a_size_of_the_script() {
    row({10, 10}, 0, 0, small(1, 1, "0.75"), [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 0.75);
    });
    row({10, 10}, 0, 0, small(1, 1, "0.75"), [](Script& s, int bar) {
        if (bar == 0) s.strategy_order("A", true, 0.75);
    });
}

// The first one is told with its numbers, the others are counted.
void one_warning_for_all() {
    row({10, 10, 10, 10}, 0, 0, small(3, 2, "0.5"), [](Script& s, int bar) {
        if (bar == 1) s.buy("A", 0.5);
        if (bar == 2) s.sell("B", 0.25);
        if (bar == 3) s.strategy_entry("C", true, 9, none, 0.125);
    });
}

void another_smallest_quantity() {
    Script script([](Script& s, int bar) {
        if (bar == 0) s.buy("A", 0.0625);
        if (bar == 1) s.buy("B", 0.25);
    });
    script.set_syminfo_metadata("qty_step", 0.125);
    play(script, {10, 10, 10});
    CHECK(script.live_position_size() == 0.25);
    CHECK(warnings(script) == small(1, 1, "0.0625", "0.125"));
}

// The entry ends what is held on the other side, as every entry does, and opens nothing.
void an_entry_that_only_closes() {
    row({10, 10, 10, 10}, 0, 1, small(1, 2, "0.5"), [](Script& s, int bar) {
        if (bar == 0) s.sell("A", 50);
        if (bar == 1) s.buy("B", 0.5);
    });
}

// The other warning tells of money that is missing for whole units.
void beside_an_entry_that_is_not_paid_for() {
    Script script([](Script& s, int bar) {
        if (bar == 0) s.buy("A", 200);
        if (bar == 1) s.buy("B", 0.5);
    });
    play(script, {10, 10, 10});
    const auto text = warnings(script);
    const auto own = small(1, 2, "0.5");
    CHECK(text.find(own.substr(0, own.size() - 1) + ",{\"args\":{\"available\":1000,\"entries\":1,") == 0);
    CHECK(text.find("\"code\":\"entries_not_paid_for\"}]") != std::string::npos);
}

// ---- What is not counted ----

void a_size_of_nothing_or_of_a_step() {
    row({10, 10, 10}, 1, 0, silent, [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 0);
        if (bar == 0) s.strategy_order("B", true, 0);
        if (bar == 1) s.buy("C", 1.75);
    });
}

// Whatever stops an entry of 5 units is no matter of this one's size.
void what_stops_a_larger_one_too() {
    const std::initializer_list<double> prices{10, 10, 10, 10};
    using Limit = std::function<void(Script&)>;
    const auto beside_ten = [](double units, const Limit& limit = {}) {
        return [=](Script& s, int bar) {
            if (limit) limit(s);
            if (bar == 0) s.buy("A", 10);
            if (bar == 2) s.buy("B", units);
        };
    };
    const auto twice = [](source::PineStrategyConfig& config) { config.pyramiding = 2; };
    row(prices, 10, 0, small(1, 3, "0.5"), beside_ten(0.5), twice);
    for (const double units : {5.0, 0.5}) {
        row(prices, 10, 0, silent, beside_ten(units)); // pyramiding
        row(prices, 10, 0, silent, beside_ten(units, [](Script& s) { s.set_pine_risk_max_position_size(10); }),
            twice);
        // The first fill of the day is the last one, and its trade is closed.
        row(prices, 0, 1, silent, beside_ten(units, [](Script& s) { s.set_pine_risk_max_intraday_filled_orders(1); }),
            twice);
        // The script may only sell.
        row(prices, 0, 0, silent, beside_ten(units, [](Script& s) { s.set_pine_risk_direction(-1); }));
    }
}

// A close or an exit of less than one step counts as one without a size, so it takes all (docs/pages/upgrading-2.0.md).
void a_close_of_less_than_a_step() {
    row({10, 10, 10, 10}, 0, 1, silent, [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 10);
        if (bar == 1) s.strategy_close("A", {}, 0.5);
    });
    row({10, 10, 8, 8}, 0, 1, silent, [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 10);
        if (bar == 1) s.strategy_exit("X", "A", none, 9, none, none, none, none, {}, 0.5);
    });
}

// ---- Several calculations on one chart bar ----

// The fill of A at the open of bar 1 calls the script there, and the close of the bar calls it again.
void a_calculation_after_a_fill() {
    const auto change = [](source::PineStrategyConfig& config) {
        config.pyramiding = 3;
        config.calc_on_order_fills = true;
    };
    Script script([](Script& s, int bar) {
        if (bar == 0) s.buy("A", 10);
        if (bar == 1) s.buy("B", 0.5);
    }, change);
    play(script, {10, 10, 10});
    REQUIRE(script.calculations == 4); // two of them on bar 1
    CHECK(warnings(script) == small(1, 2, "0.5"));
}

// The same call at every trade of a live bar is one entry. The next bar brings another one.
void a_live_bar_with_several_calculations() {
    Script script([](Script& s, int bar) {
        if (bar >= 2) s.buy("A", 0.5);
    }, {}, true);
    const std::vector<Bar> history{{10, 10, 10, 10, 1, minute}, {10, 10, 10, 10, 1, 2 * minute}};
    // A mark before the first trade says that this feed sends marks.
    REQUIRE(script.stream_begin(history.data(), 2, "1", "1") && script.stream_push_calculation(10, 3 * minute));
    std::uint64_t number = 0;
    std::string behind_one_bar;
    for (const std::int64_t open : {3 * minute, 4 * minute}) {
        for (std::int64_t time = open + 1000; time <= open + 3000; time += 1000)
            REQUIRE(script.stream_push_tick({time, ++number, 10, 1}) && script.stream_push_calculation(10, time));
        if (open == 3 * minute) behind_one_bar = warnings(script);
    }
    REQUIRE(script.stream_advance_time(5 * minute) && script.stream_end(false));
    REQUIRE(script.last_error().empty());
    REQUIRE(script.calculations == 10); // four of them on each live bar
    CHECK(behind_one_bar == small(1, 3, "0.5"));
    CHECK(warnings(script) == small(2, 3, "0.5"));
}
} // namespace

int main() {
    test("money that buys no unit", money_that_buys_no_unit);
    test("a size of the script", a_size_of_the_script);
    test("one warning for all", one_warning_for_all);
    test("another smallest quantity", another_smallest_quantity);
    test("an entry that only closes", an_entry_that_only_closes);
    test("beside an entry that is not paid for", beside_an_entry_that_is_not_paid_for);
    test("a size of nothing or of a step", a_size_of_nothing_or_of_a_step);
    test("what stops a larger one too", what_stops_a_larger_one_too);
    test("a close of less than a step", a_close_of_less_than_a_step);
    test("a calculation after a fill", a_calculation_after_a_fill);
    test("a live bar with several calculations", a_live_bar_with_several_calculations);
    return r4_test::failures ? 1 : 0;
}
