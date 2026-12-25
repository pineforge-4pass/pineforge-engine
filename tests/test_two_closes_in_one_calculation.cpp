// SPDX-License-Identifier: Apache-2.0
// A script calls two closes in one calculation, and units stay open. The second close counts on what the calls
// before it leave ("the book" of docs/order-machine.md) and not on what is open. Each row begins with the half
// sentence of "7. Closes" there that it holds.
//
// The comment of a row says what is recorded on TradingView, always with other prices. "At the close" is
// process_orders_on_close: there the same orders trade at the close of the bar that calls them. The prices and
// times of this file are made up.
//
// Beside each row the same lots get one close of everything, and nothing stays open. So no row is right only
// because its orders don't trade.
//
// Red in 1.16.0: there the second close took all that was open. The calls of the first three rows ended flat.
#include "order_rules_fixture.hpp"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

using namespace order_rules_test;

namespace {

struct Held {
    const char* name;
    double units; // those of a short are below 0
};

// Opens its lots with the calls of bar 0, 1 and so on, and makes the calls of its row in bar 2.
class Closer final : public pineforge::source::PineStrategyHost {
public:
    Closer(const std::vector<Held>& lots, bool any, bool on_close, void (*calls)(Closer&))
        : lots_(lots), calls_(calls) {
        attach_pine_execution_adapter();
        pineforge::source::PineStrategyConfig config;
        config.pyramiding = 3;
        config.close_entries_rule_any = any;
        config.process_orders_on_close = on_close;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const auto bar = static_cast<std::size_t>(pine_bar_index());
        if (bar < lots_.size())
            strategy_entry(lots_[bar].name, lots_[bar].units > 0, none, none, std::abs(lots_[bar].units));
        if (bar == 2) calls_(*this);
    }

private:
    std::vector<Held> lots_;
    void (*calls_)(Closer&);
};

// The closed trades, then the open lots. "+2 1:110 3:130" is two units that are bought in bar 1 at 110 and sold in
// bar 3 at 130. An open lot ends with its entry.
struct Trades {
    const char* at_the_opening; // orders trade at the next opening
    const char* at_the_close;   // or with process_orders_on_close
};

struct Row {
    const char* name;
    bool any; // close_entries_rule = "ANY"
    std::vector<Held> lots;
    void (*calls)(Closer&);
    Trades trades;
    Trades alone; // what one close of everything makes of the same lots
};

const Row rows[] = {
    // "fewer lots in the book than in scope, do nothing and keep any older close": two lots are open, and the book
    // shows one. So the first close stands alone. It sells the 5 units of C, and the list of trades takes them from
    // the oldest lot on: R's 2, then 3 of C's.
    // Recorded where a stop waits far away from the price as well. At the close recorded with lots of 1 and 4: the one
    // that is named is closed, and the other one stays.
    {"one entry, then everything", false, {{"R", 2}, {"C", 5}},
     [](Closer& script) {
         script.strategy_close("C");
         script.strategy_close_all();
     },
     {"+2 1:110 3:130, +3 2:120 3:130, +2 2:120", "+2 0:100 2:120, +3 1:110 2:120, +2 1:110"},
     {"+2 1:110 3:130, +5 2:120 3:130", "+2 0:100 2:120, +5 1:110 2:120"}},

    // "All exits of the scope's lots fall asleep, also when the close then does nothing": with the rule "ANY" the
    // first close gives each lot an exit of its own. The second one puts them to sleep, and the book has no units
    // left for others.
    // Recorded. At the close it is derived.
    {"everything twice, ANY", true, {{"R", -9}, {"R", -9}},
     [](Closer& script) {
         script.strategy_close_all();
         script.strategy_close_all();
     },
     {"-9 1:110, -9 2:120", "-9 0:100, -9 1:110"},
     {"-9 1:110 3:130, -9 2:120 3:130", "-9 0:100 2:120, -9 1:110 2:120"}},

    // "Take the least of the request, the scope's holdings and what P still shows on that side": the book shows the
    // 2 units of the new entry. So the second close buys 2, in the place of the first one, and they end 2 of the
    // old 3.
    // Recorded where a later call takes the place of the entry. That the entry's own 2 units stay is recorded with a lot
    // of 4: 2 of them are closed, 2 old and 2 new ones stay. At the close recorded with a lot of 4 and 3 new units: the
    // second close takes 3 of the 4.
    {"everything, an entry, everything", false, {{"R", -3}},
     [](Closer& script) {
         script.strategy_close_all();
         script.strategy_entry("R", false, none, none, 2);
         script.strategy_close_all();
     },
     {"-2 1:110 3:130, -1 1:110, -2 3:130", "-2 0:100 2:120, -1 0:100, -2 2:120"},
     {"-3 1:110 3:130", "-3 0:100 2:120"}},

    // With two old lots it is the half sentence of the first row again: the book shows one lot, so the first close
    // stands, and it ends all that is old.
    // Recorded. An exit and an entry that are called there behind these three touch none of the trades here. At the close
    // recorded with lots of 2 and 1 and an entry of 1: the old lots are closed, and the new one stays.
    {"everything, an order, everything, two lots", false, {{"S", 1}, {"P", 5}},
     [](Closer& script) {
         script.strategy_close_all();
         script.strategy_order("P", true, 1);
         script.strategy_close_all();
     },
     {"+1 1:110 3:130, +5 2:120 3:130, +1 3:130", "+1 0:100 2:120, +5 1:110 2:120, +1 2:120"},
     {"+1 1:110 3:130, +5 2:120 3:130", "+1 0:100 2:120, +5 1:110 2:120"}},
};

void close_everything(Closer& script) { script.strategy_close_all(); }

void play(const Row& row, bool on_close, bool alone) {
    Closer script(row.lots, row.any, on_close, alone ? close_everything : row.calls);
    const auto bars = minutes({still(100), still(110), still(120), still(130)});
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    REQUIRE(script.last_error().empty() && script.last_run_status() == 0);

    const Trades& trades = alone ? row.alone : row.trades;
    const std::string expected = on_close ? trades.at_the_close : trades.at_the_opening;
    const std::string got = order_rules_test::text(script);
    if (got != expected) std::printf(" it has \"%s\" and not \"%s\"\n", got.c_str(), expected.c_str());
    CHECK(got == expected);
}

void every_row() {
    for (const Row& row : rows)
        for (const bool on_close : {false, true})
            for (const bool alone : {false, true}) {
                std::string name = row.name;
                name += on_close ? ", at the close" : ", at the next opening";
                if (alone) name += ", one close alone";
                test(name.c_str(), [&] { play(row, on_close, alone); });
            }
}

}  // namespace

int main() {
    every_row();
    std::printf("test_two_closes_in_one_calculation: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
