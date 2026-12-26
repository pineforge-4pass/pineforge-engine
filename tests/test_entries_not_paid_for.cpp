// SPDX-License-Identifier: Apache-2.0
// An entry or a plain order of a script that the account can't pay is refused whole, at its call or at its fill
// (docs/order-machine.md, "Funds at the call" and "Funds at the fill"). The run says so in one warning: how many there
// were and, of the first one, its chart bar, the money that it needed and the money that was free for it. It changes no
// trade.
//
// The prices and sizes are made up. A position needs its whole value and nobody takes a fee, so 1,000 of money carry
// 100 units at 10, and each row can be worked out by hand.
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
    }

    void on_source_bar(const Bar&) override {
        ++calculations;
        calls(*this, pine_bar_index());
    }

    void buy(const char* id, double units) { strategy_entry(id, true, none, none, units); }
    void sell(const char* id, double units) { strategy_entry(id, false, none, none, units); }
    // An order of the program's own, beside those of the script.
    void send(double units) { submit(r4_test::tx(units, "own")); }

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

// What the run says of so many entries. The first one belongs to the bar that opens at this minute. `of`: how many have
// asked for their money, 0 where all of them were refused.
std::string unpaid(int entries, int at, const std::string& needed, const std::string& available, int of = 0) {
    return "[{\"args\":{\"available\":" + available + ",\"entries\":" + std::to_string(entries)
        + ",\"hint\":\"The account can't pay for these entries, so each was refused whole: use a smaller size, more"
          " initial_capital or, if the market has one, a lower margin rate (margin_long and margin_short in a"
          " script).\",\"needed\":" + needed + ",\"of_entries\":" + std::to_string(of ? of : entries)
        + ",\"time_ms\":" + std::to_string(at * minute) + "},\"code\":\"entries_not_paid_for\"}]";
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

void two_entries_at_once(source::PineStrategyConfig& config) { config.pyramiding = 2; }

// ---- At the call ----

// 200 units at 10 need 2,000.
void refused_at_the_call() {
    for (const bool buys : {true, false}) {
        row({10, 10, 10}, 0, 0, unpaid(1, 1, "2000", "1000"), [=](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("A", buys, none, none, 200);
        });
        row({10, 10, 10}, 0, 0, unpaid(1, 1, "2000", "1000"), [=](Script& s, int bar) {
            if (bar == 0) s.strategy_order("A", buys, 200);
        });
    }
}

// The first one is told with its numbers, the others are counted.
void one_warning_for_all() {
    row({10, 10, 12, 10}, 0, 0, unpaid(3, 2, "2000", "1000"), [](Script& s, int bar) {
        if (bar == 1) s.buy("A", 200);
        if (bar == 2) s.sell("B", 300);
        if (bar == 3) s.buy("C", 400);
    });
}

void an_amount_with_a_fraction() {
    row({10.25, 10.25}, 0, 0, unpaid(1, 1, "1030.125", "1000"), [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 100.5);
    });
}

// One unit at 100 is worth 5,000 where a point is worth 50.
void a_contract_beyond_the_account() {
    Script script([](Script& s, int bar) {
        if (bar == 0) s.buy("A", 1);
    });
    script.set_syminfo_pointvalue(50);
    play(script, {100, 100});
    CHECK(script.live_position_size() == 0);
    CHECK(warnings(script) == unpaid(1, 1, "5000", "1000"));
}

// 95 units cost 950 at 10. Their stop lies at 11, where they need 1,045.
void refused_for_its_own_price() {
    row({10, 10}, 0, 0, unpaid(1, 1, "1045", "1000"), [](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("A", true, none, 11, 95);
    });
}

// 60 units are held and take 600 of the money. 400 are free for the next 60.
void beside_a_position() {
    row({10, 10, 10}, 60, 0, unpaid(1, 2, "600", "400", 2), [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 60);
        if (bar == 1) s.buy("B", 60);
    }, two_entries_at_once);
}

// Each order costs 0.15. Two of them and that of the 5 units leave 999.55, which is what the 5 are worth. So nothing is
// free, also where the subtraction leaves some last bits.
void beside_a_position_that_takes_all() {
    row({199.91, 199.91, 199.91, 199.91, 199.91}, 5, 1, unpaid(1, 4, "199.91", "0", 3), [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 1);
        if (bar == 1) s.strategy_close("A");
        if (bar == 2) s.buy("B", 5);
        if (bar == 3) s.buy("C", 1);
    }, [](source::PineStrategyConfig& config) {
        two_entries_at_once(config);
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.15;
    });
}

// A plain order is never cut. 150 of its 200 units would stay open behind the 50 that are held short.
void a_turn_by_a_plain_order() {
    row({10, 10, 10}, -50, 0, unpaid(1, 2, "1500", "1000", 2), [](Script& s, int bar) {
        if (bar == 0) s.sell("A", 50);
        if (bar == 1) s.strategy_order("B", true, 200);
    });
}

// ---- At the fill ----

// 100 units at 10 are all that the money carries, and the next bar opens at 11.
void refused_at_the_fill() {
    for (const bool buys : {true, false}) {
        row({10, 11, 11}, 0, 0, unpaid(1, 2, "1100", "1000"), [=](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("A", buys, none, none, 100);
        });
        row({10, 11, 11}, 0, 0, unpaid(1, 2, "1100", "1000"), [=](Script& s, int bar) {
            if (bar == 0) s.strategy_order("A", buys, 100);
        });
        // At the price of the call and at a lower one it trades.
        for (const double opening : {10., 9.})
            row({10, opening, opening}, buys ? 100 : -100, 0, silent, [=](Script& s, int bar) {
                if (bar == 0) s.strategy_entry("A", buys, none, none, 100);
            });
    }
}

// The highest price for 3 units is a third of 1,000, cut to ten decimals. The warning still says 1,000.
void a_highest_price_that_was_cut() {
    row({333.33, 334}, 0, 0, unpaid(1, 2, "1002", "1000"), [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 3);
    });
}

void at_the_call_and_at_the_fill() {
    row({10, 10, 11}, 0, 0, unpaid(2, 1, "2000", "1000"), [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 200);
        if (bar == 1) s.buy("A", 100);
    });
    row({10, 11, 11}, 0, 0, unpaid(2, 2, "1100", "1000"), [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 100);
        if (bar == 1) s.buy("A", 200);
    });
}

// A close asks for no money, nor does an entry that pyramiding stops or one that may only close. So two have asked.
void of_how_many_entries() {
    row({10, 10, 10, 10, 10}, 0, 1, unpaid(1, 4, "2000", "1000", 2), [](Script& s, int bar) {
        if (bar == 0) s.buy("A", 10);
        if (bar == 1) s.buy("B", 10);
        if (bar == 2) s.strategy_close("A");
        if (bar == 3) s.buy("C", 200);
    });
    row({10, 10, 10, 10}, 0, 1, unpaid(1, 3, "2000", "1000", 2), [](Script& s, int bar) {
        s.set_pine_risk_direction(1);
        if (bar == 0) s.buy("A", 10);
        if (bar == 1) s.sell("B", 200);
        if (bar == 2) s.buy("C", 200);
    });
}

// ---- What is no such refusal ----

// The entry loses its own units and closes the 50 that are held short.
void an_entry_that_is_only_cut() {
    row({10, 10, 10, 10}, 0, 1, silent, [](Script& s, int bar) {
        if (bar == 0) s.sell("A", 50);
        if (bar == 1) s.buy("B", 200);
    });
}

// Entry B asks for 200 units beside the 10 of A. Without a limit the money refuses it.
Script::Calls beside_ten(std::function<void(Script&)> limit = {}) {
    return [limit = std::move(limit)](Script& s, int bar) {
        if (limit) limit(s);
        if (bar == 0) s.buy("A", 10);
        if (bar == 2) s.buy("B", 200);
    };
}

void a_limit_that_stops_it() {
    const std::initializer_list<double> prices{10, 10, 10, 10};
    row(prices, 10, 0, unpaid(1, 3, "2000", "900", 2), beside_ten(), two_entries_at_once);
    // pyramiding, also where an order with the same ID waits.
    row(prices, 10, 0, silent, beside_ten());
    int waiting = 0;
    row(prices, 10, 0, silent, [&](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("B", true, 1, none, 10);
        if (bar == 0) s.buy("A", 10);
        if (bar == 1) waiting = s.pending_order_count();
        if (bar == 2) s.strategy_entry("B", true, 1, none, 200);
    });
    CHECK(waiting == 1);
    // The limit on the position leaves it nothing, or fewer units than the money pays for.
    row(prices, 10, 0, silent, beside_ten([](Script& s) { s.set_pine_risk_max_position_size(10); }),
        two_entries_at_once);
    row(prices, 15, 0, silent, beside_ten([](Script& s) { s.set_pine_risk_max_position_size(15); }),
        two_entries_at_once);
    // The first fill of the day is the last one, and its trade is closed.
    row(prices, 0, 1, silent, beside_ten([](Script& s) { s.set_pine_risk_max_intraday_filled_orders(1); }),
        two_entries_at_once);
    // The script may only sell.
    row(prices, 0, 0, silent, [](Script& s, int bar) {
        s.set_pine_risk_direction(-1);
        if (bar == 0) s.buy("A", 200);
    });
}

// With a margin on one side only and an even minimum move the other side is shut, whatever money there is.
void a_side_that_is_shut() {
    for (const bool buys : {true, false}) {
        Script script([=](Script& s, int bar) {
            if (bar == 0) s.strategy_entry("A", buys, none, none, 200);
        }, [](source::PineStrategyConfig& config) {
            config.margin_long = 0;
            config.margin_short = 100;
        });
        script.set_syminfo_mintick(0.02);
        script.set_syminfo_metadata("pricescale", 100);
        script.set_syminfo_metadata("minmove", 2);
        play(script, {10, 10});
        CHECK(script.live_position_size() == 0);
        CHECK(warnings(script) == (buys ? silent : unpaid(1, 1, "2000", "1000")));
    }
}

// ---- Several calculations on one chart bar ----

void calculate_after_fills(source::PineStrategyConfig& config) {
    config.pyramiding = 3;
    config.calc_on_order_fills = true;
}

// The fill of A at the open of bar 1 calls the script there, and the close of the bar calls it again.
void a_calculation_after_a_fill() {
    const std::initializer_list<double> prices{10, 10, 10, 10};
    const auto at = [](int from, int to, std::initializer_list<const char*> ids) {
        return [=, names = std::vector<const char*>(ids)](Script& s, int bar) {
            if (bar == 0) s.buy("A", 10);
            for (const char* id : names)
                if (bar >= from && bar <= to) s.buy(id, 200);
        };
    };
    Script twice(at(1, 1, {"B"}), calculate_after_fills);
    play(twice, prices);
    REQUIRE(twice.calculations == 5); // two of them on bar 1
    CHECK(warnings(twice) == unpaid(1, 2, "2000", "900", 2));
    row(prices, 10, 0, unpaid(2, 2, "2000", "900", 3), at(1, 1, {"B", "C"}), calculate_after_fills);
    row(prices, 10, 0, unpaid(3, 2, "2000", "900", 4), at(1, 3, {"B"}), calculate_after_fills);
    // An order of the bar before that is refused at the open is another one.
    for (const auto& change : {Script::Change{}, Script::Change{calculate_after_fills}})
        row({10, 11, 11}, 0, 0, unpaid(2, 2, "1100", "1000"), [](Script& s, int bar) {
            if (bar < 2) s.buy("A", 100);
        }, change);
}

// Two bars at 10 from minute 1 on, and then live bars of single trades. `between` comes behind the first live bar's
// last trade.
void stream(Script& script, std::initializer_list<std::vector<double>> bars,
            const std::function<void()>& between = {}) {
    const std::vector<Bar> history{{10, 10, 10, 10, 1, minute}, {10, 10, 10, 10, 1, 2 * minute}};
    std::int64_t open = 3 * minute;
    // A mark before the first trade says that this feed sends marks.
    REQUIRE(script.stream_begin(history.data(), 2, "1", "1") && script.stream_push_calculation(10, open));
    std::uint64_t number = 0;
    for (const auto& prices : bars) {
        std::int64_t time = open;
        for (const double price : prices) {
            time += 1000;
            REQUIRE(script.stream_push_tick({time, ++number, price, 1}) && script.stream_push_calculation(price, time));
        }
        if (between && open == 3 * minute) between();
        open += minute;
    }
    REQUIRE(script.stream_advance_time(open) && script.stream_end(false));
    REQUIRE(script.last_error().empty());
}

// The same call at every trade of a live bar is one entry. The next bar brings another one.
void a_live_bar_with_several_calculations() {
    Script script([](Script& s, int bar) {
        if (bar >= 2) s.buy("A", 200);
    }, {}, true);
    std::string behind_one_bar;
    stream(script, {{10, 10, 10}, {10, 10}}, [&] { behind_one_bar = warnings(script); });
    REQUIRE(script.calculations == 9);
    CHECK(behind_one_bar == unpaid(1, 3, "2000", "1000"));
    CHECK(warnings(script) == unpaid(2, 3, "2000", "1000"));
}

// At 10 the money carries the entry, and the next trade at 11 refuses it. At 11 the call is refused. All of them are
// one entry of this bar.
void refused_at_the_fill_and_called_again() {
    Script script([](Script& s, int bar) {
        if (bar >= 2) s.buy("A", 100);
    }, {}, true);
    stream(script, {{10, 11, 10, 11}});
    REQUIRE(script.calculations == 7);
    CHECK(script.live_position_size() == 0);
    CHECK(warnings(script) == unpaid(1, 3, "1100", "1000"));
}

// At the trade of 11 the call is refused, and at the bar's close of 10 it is not. Then the next bar opens at 11 and
// refuses the order. That is still the one entry of the first bar.
void refused_at_the_call_and_later_at_the_fill() {
    Script script([](Script& s, int) {
        if (s.calculations == 3 || s.calculations == 5) s.buy("A", 100);
    }, {}, true);
    stream(script, {{11, 10}, {11}});
    REQUIRE(script.calculations == 7);
    CHECK(script.live_position_size() == 0);
    CHECK(warnings(script) == unpaid(1, 3, "1100", "1000"));
}

// A script that calculates at the close alone counts the same live as over history.
void live_as_over_history() {
    const auto calls = [](Script& s, int bar) {
        if (bar >= 2) s.buy("A", 100);
    };
    Script live(calls), history(calls);
    stream(live, {{11, 10}, {11, 11}});
    const std::vector<Bar> bars{{10, 10, 10, 10, 1, minute}, {10, 10, 10, 10, 1, 2 * minute},
                                {11, 11, 10, 10, 1, 3 * minute}, {11, 11, 11, 11, 1, 4 * minute}};
    history.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    REQUIRE(history.last_error().empty());
    for (auto* script : {&live, &history}) {
        CHECK(script->calculations == 4);
        CHECK(warnings(*script) == unpaid(2, 4, "1100", "1000"));
    }
}

// ---- Orders of the program's own, beside those of the script ----

void an_order_of_the_program() {
    row({10, 10}, 0, 0, unpaid(1, 1, "2000", "1000"), [](Script& s, int bar) {
        if (bar == 0) s.send(200);
    });
    row({10, 11, 11}, 0, 0, unpaid(1, 2, "1100", "1000"), [](Script& s, int bar) {
        if (bar == 0) s.send(100);
    });
}
} // namespace

int main() {
    test("refused at the call", refused_at_the_call);
    test("one warning for all", one_warning_for_all);
    test("an amount with a fraction", an_amount_with_a_fraction);
    test("a contract beyond the account", a_contract_beyond_the_account);
    test("refused for its own price", refused_for_its_own_price);
    test("beside a position", beside_a_position);
    test("beside a position that takes all", beside_a_position_that_takes_all);
    test("a turn by a plain order", a_turn_by_a_plain_order);
    test("refused at the fill", refused_at_the_fill);
    test("a highest price that was cut", a_highest_price_that_was_cut);
    test("at the call and at the fill", at_the_call_and_at_the_fill);
    test("of how many entries", of_how_many_entries);
    test("an entry that is only cut", an_entry_that_is_only_cut);
    test("a limit that stops it", a_limit_that_stops_it);
    test("a side that is shut", a_side_that_is_shut);
    test("a calculation after a fill", a_calculation_after_a_fill);
    test("a live bar with several calculations", a_live_bar_with_several_calculations);
    test("refused at the fill and called again", refused_at_the_fill_and_called_again);
    test("refused at the call and later at the fill", refused_at_the_call_and_later_at_the_fill);
    test("live as over history", live_as_over_history);
    test("an order of the program", an_order_of_the_program);
    return r4_test::failures ? 1 : 0;
}
