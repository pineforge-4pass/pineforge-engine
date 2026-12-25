// SPDX-License-Identifier: Apache-2.0
// All calls of strategy_close without a number of their own are one close, as one written strategy.close
// is in Pine (CHANGELOG.md, 2.0.0). A C++ program that sends several can get less closed than it asks
// for. The run says so once and names the way out, and it changes no trade.
//
// The units are those of one close (docs/order-machine.md, "Into the book", "Closes" and "What an exit covers"):
//   by default one order closes. The later call takes its place, whatever entry it names. The older one
//   stays when the later one finds nothing, and a share counts from what is held;
//   with "ANY" each entry has its own order. A second call for the same entry in one calculation gets no
//   more than the first has left over. Once an entry has given units to a close, it gives it no more, and
//   a share counts from what opened the entry.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "native_current_fixture.hpp"

#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using r4_test::near;
using r4_test::test;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr bool fifo = false, any = true;           // the two values of close_entries_rule
constexpr bool one_entry = false, two_entries = true;

struct Script final : source::PineStrategyHost {
    using Calls = std::function<void(Script&, int)>;

    Script(bool rule, bool on_close, bool two, Calls send) : both(two), calls(std::move(send)) {
        source::PineStrategyConfig config;
        config.close_entries_rule_any = rule;
        config.process_orders_on_close = on_close;
        config.pyramiding = 3;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        // Every fact of the symbol, so no other warning joins those below.
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("A", true, none, none, 100);
        if (bar == 1 && both) strategy_entry("B", true, none, none, 200);
        calls(*this, bar);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (at_fill && fill.request().label == "C") at_fill(*this, fill.interval_index());
    }

    // Closes this share of the entry, or all of it. No number means the short form of the call.
    void close(const char* entry, double percent = none) { strategy_close(entry, {}, none, percent); }
    void close(const char* entry, double percent, std::uint64_t number) {
        strategy_close(entry, {}, none, percent, false, number);
    }

    bool both;
    Calls calls, at_fill;
};

// Seven bars of one price. The first opens at minute 1. An order trades at the open of the next bar, with
// orders on the close at the close of its own.
void play(Script& script) {
    std::vector<Bar> bars;
    for (int bar = 0; bar < 7; ++bar) bars.push_back({8, 8, 8, 8, 1, 60000 * static_cast<std::int64_t>(bar + 1)});
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    REQUIRE(script.last_error().empty());
    REQUIRE(script.script_bars_processed() == static_cast<int>(bars.size()));
}

std::string warnings(Script& script) {
    const char* text = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    return text ? text : "";
}

const std::string silent = "[]";

// What the run says when closes count as one, on the bar that opens at this minute.
std::string as_one(bool rule, const std::string& first, const std::string& last, int minute) {
    const std::string hint = rule == any
        ? "With close_entries_rule_any, a second strategy_close of one entry in one calculation takes the place"
          " of the first and gets no more than the first has left over, so less is closed than the two ask for,"
          " or nothing. Send one close for all that is wanted; numbers don't help here."
        : "In one calculation, calls of strategy_close without a number of their own count as one close, and"
          " only the last one trades. Give closes of different entries a number each as the last argument,"
          " callsite_token, counted from 1. For one entry send one close for all that is wanted.";
    return "[{\"args\":{\"first\":\"" + first + "\",\"hint\":\"" + hint + "\",\"last\":\"" + last
        + "\",\"time_ms\":" + std::to_string(minute * 60000) + "},\"code\":\"closes_count_as_one\"}]";
}

// What it says when an entry has given units to an earlier close without a number.
std::string served(const std::string& entry, int minute) {
    return "[{\"args\":{\"entry\":\"" + entry + "\",\"hint\":\"With close_entries_rule_any, a close takes units"
        " from an entry only once, and all calls of strategy_close without a number of their own are one close."
        " An earlier one has closed a part of this entry, so this one closes nothing of it. Give each step a"
        " number of its own as the last argument, callsite_token: 1, 2, 3, and from 1 again for the next"
        " entry.\",\"time_ms\":" + std::to_string(minute * 60000)
        + "},\"code\":\"entry_served_by_earlier_close\"}]";
}

// Entry A with 100 units and, with two entries, B with 200 are held from bar 2 on. `held` is what the
// closes have left of them at the end.
void row(bool rule, bool entries, double held, const std::string& says, Script::Calls calls,
         bool on_close = false) {
    Script script(rule, on_close, entries, std::move(calls));
    play(script);
    near(script.live_position_size(), held);
    CHECK(warnings(script) == says);
}

// ---- Two closes in one calculation, by default ----

void two_entries_by_default(bool on_close) {
    row(fifo, two_entries, 100, as_one(fifo, "A", "B", 3), [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A");
        s.close("B");
    }, on_close);
}

void a_loop_over_the_entries() {
    row(fifo, two_entries, 100, as_one(fifo, "A", "B", 3), [](Script& s, int bar) {
        for (const char* entry : {"A", "B"})
            if (bar == 2) s.close(entry);
    });
}

void a_part_and_then_all() {
    row(fifo, one_entry, 30, as_one(fifo, "A", "A", 3), [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", 30);
        s.close("A");
    });
}

void a_part_twice() {
    row(fifo, one_entry, 70, as_one(fifo, "A", "A", 3), [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", 30);
        s.close("A", 30);
    });
}

// C trades at the open of bar 3, and the program answers its fill.
void two_entries_at_a_fill() {
    Script script(fifo, false, two_entries, [](Script& s, int bar) {
        if (bar == 2) s.strategy_order("C", true, 1);
    });
    script.at_fill = [](Script& s, int) {
        s.close("A");
        s.close("B");
    };
    play(script);
    near(script.live_position_size(), 101);
    CHECK(warnings(script) == as_one(fifo, "A", "B", 4));
}

// Bar 2 loses a close and bar 4 the next one. A run tells of the first.
void once_a_run() {
    row(fifo, two_entries, 70, as_one(fifo, "A", "B", 3), [](Script& s, int bar) {
        if (bar == 2) {
            s.close("A");
            s.close("B");
        }
        if (bar == 4) {
            s.close("B", 30);
            s.close("B", 30);
        }
    });
}

// ---- The same with "ANY" ----

void any_a_part_and_then_all() {
    row(any, one_entry, 30, as_one(any, "A", "A", 3), [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", 30);
        s.close("A");
    });
}

void any_all_twice() {
    row(any, one_entry, 100, as_one(any, "A", "A", 3), [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A");
        s.close("A");
    });
}

void any_a_part_twice_beside_another_entry() {
    row(any, two_entries, 270, as_one(any, "A", "A", 3), [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", 30);
        s.close("A", 30);
    });
}

void any_all_and_then_a_part_beside_another_entry() {
    row(any, two_entries, 270, as_one(any, "A", "A", 3), [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A");
        s.close("A", 30);
    });
}

// ---- With "ANY" on a later bar ----

void any_one_line_on_two_bars(bool on_close) {
    row(any, one_entry, 70, served("A", 4), [](Script& s, int bar) {
        if (bar == 2 || bar == 3) s.close("A", 30);
    }, on_close);
}

void any_two_lines_on_two_bars() {
    row(any, one_entry, 70, served("A", 4), [](Script& s, int bar) {
        if (bar == 2) s.close("A", 30);
        if (bar == 3) s.close("A", 30);
    });
}

void any_a_part_and_all_on_the_next_bar() {
    row(any, one_entry, 70, served("A", 4), [](Script& s, int bar) {
        if (bar == 2) s.close("A", 30);
        if (bar == 3) s.close("A");
    });
}

// The first close goes on for a lot of its entry that opens later, so it has its share of that one, too.
void any_a_second_lot_that_the_first_close_has_served() {
    row(any, one_entry, 140, served("A", 5), [](Script& s, int bar) {
        if (bar == 2) s.close("A", 30);
        if (bar == 3) s.strategy_entry("A", true, none, none, 100);
        if (bar == 4) s.close("A", 30);
    });
}

// ---- Silent, because all that was asked for is closed, or the call has a number ----

void the_later_one_finds_nothing() {
    row(fifo, one_entry, 0, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A");
        s.close("B");
    });
    row(fifo, one_entry, 0, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A");
        s.close("A");
    });
}

void numbers_of_their_own() {
    row(fifo, two_entries, 0, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", none, 1);
        s.close("B", none, 2);
    });
    // One number for both is what the program has asked for.
    row(fifo, two_entries, 100, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", none, 1);
        s.close("B", none, 1);
    });
    // Two closes of one entry that ask for more than it holds take the rest from B, 30 units here. So the
    // words ask for one close where the entry is the same.
    row(fifo, two_entries, 170, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", none, 1);
        s.close("A", 30, 2);
    });
    // Here numbers don't help, as the words for "ANY" say: 40 units are closed.
    row(any, one_entry, 60, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", 30, 1);
        s.close("A", none, 2);
    });
    row(any, one_entry, 40, silent, [](Script& s, int bar) {
        if (bar == 2) s.close("A", 30, 1);
        if (bar == 3) s.close("A", 30, 2);
    });
    row(any, one_entry, 70, silent, [](Script& s, int bar) {
        if (bar == 2 || bar == 3) s.close("A", 30, 1);
    });
}

void any_two_entries() {
    row(any, two_entries, 0, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A");
        s.close("B");
    });
    row(any, two_entries, 210, silent, [](Script& s, int bar) {
        if (bar == 2) s.close("A", 30);
        if (bar == 3) s.close("B", 30);
    });
}

void the_last_one_ends_the_entry(bool rule) {
    row(rule, two_entries, 200, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A", 30);
        s.close("A");
    });
}

void any_all_twice_beside_another_entry() {
    row(any, two_entries, 200, silent, [](Script& s, int bar) {
        if (bar != 2) return;
        s.close("A");
        s.close("A");
    });
}

// By default the older one has traded by then, so 30 and then 21 units are closed.
void two_bars_by_default() {
    row(fifo, one_entry, 49, silent, [](Script& s, int bar) {
        if (bar == 2 || bar == 3) s.close("A", 30);
    });
}

// strategy_cancel_all ends the first close, so the second lot of the entry has given it nothing yet.
void any_a_second_lot_that_no_close_has_served() {
    row(any, one_entry, 140, silent, [](Script& s, int bar) {
        if (bar == 2) s.close("A", 30);
        if (bar == 3) {
            s.strategy_cancel_all();
            s.strategy_entry("A", true, none, none, 100);
        }
        if (bar == 4) s.close("A", 30);
    });
}

void any_the_next_entry_of_the_same_name() {
    row(any, one_entry, 70, silent, [](Script& s, int bar) {
        if (bar == 2) s.close("A", 30);
        if (bar == 3) s.strategy_order("O", false, 70);
        if (bar == 4) s.strategy_entry("A", true, none, none, 100);
        if (bar == 5) s.close("A", 30);
    });
}
} // namespace

int main() {
    test("two entries", [] { two_entries_by_default(false); });
    test("two entries, orders on the close", [] { two_entries_by_default(true); });
    test("a loop over the entries", a_loop_over_the_entries);
    test("a part and then all", a_part_and_then_all);
    test("a part twice", a_part_twice);
    test("two entries at a fill", two_entries_at_a_fill);
    test("once a run", once_a_run);
    test("any: a part and then all", any_a_part_and_then_all);
    test("any: all twice", any_all_twice);
    test("any: a part twice beside another entry", any_a_part_twice_beside_another_entry);
    test("any: all and then a part beside another entry", any_all_and_then_a_part_beside_another_entry);
    test("any: one line on two bars", [] { any_one_line_on_two_bars(false); });
    test("any: one line on two bars, orders on the close", [] { any_one_line_on_two_bars(true); });
    test("any: two lines on two bars", any_two_lines_on_two_bars);
    test("any: a part and all on the next bar", any_a_part_and_all_on_the_next_bar);
    test("any: a second lot that the first close has served", any_a_second_lot_that_the_first_close_has_served);
    test("the later one finds nothing", the_later_one_finds_nothing);
    test("numbers of their own", numbers_of_their_own);
    test("any: two entries", any_two_entries);
    test("the last one ends the entry", [] { the_last_one_ends_the_entry(fifo); });
    test("any: the last one ends the entry", [] { the_last_one_ends_the_entry(any); });
    test("any: all twice beside another entry", any_all_twice_beside_another_entry);
    test("two bars by default", two_bars_by_default);
    test("any: a second lot that no close has served", any_a_second_lot_that_no_close_has_served);
    test("any: the next entry of the same name", any_the_next_entry_of_the_same_name);
    return r4_test::failures ? 1 : 0;
}
