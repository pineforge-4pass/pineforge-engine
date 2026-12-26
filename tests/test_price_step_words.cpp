// SPDX-License-Identifier: Apache-2.0
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// TradingView knows the price step of the market. Here somebody has to name it: `loss=`, `profit=`, the distances of a
// trailing stop, slippage and syminfo.mintick count in it, and fills are rounded to it. Without a name the run counts in
// steps of 0.01. A script for Taiwan's index future with loss=50 then has its stop half a point from its entry, where
// TradingView has it 50 points away. So the run says it once: with the script's first distance, and with what the newest
// 250 bars show of the market's own step. All prices are made up.

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
const std::string file = " in the symbol's file (--syminfo, or PINEFORGE_SYMINFO)";
const std::string nobody = "No price step was given, so this run counts in steps of 0.01";
const std::string all_of_them = ", and so do loss=, profit=, slippage and syminfo.mintick.";
const std::string goes = " If it is 0.01, name that, and this line goes away.";
const std::string adjusted = " Prices adjusted for splits or dividends lie between steps as well: then the market's own"
                             " step is right, for shares mostly 0.01.";
std::string lie_between(const char* share, const char* price) {
    return std::string(" More than ") + share + " of the newest prices lie between two steps, such as " + price
        + ", and fills are rounded.";
}
std::string multiple(const char* step, const std::string& place = file) {
    return std::string(" Every newer price is a multiple of ") + step + ": if that is your market's own step, name it"
        + place + ": {\"mintick\": " + step + "}.";
}

struct Script final : source::PineStrategyHost {
    double loss = none, profit = none, trail_points = none, trail_offset = none;
    explicit Script(int slippage = 0) {
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.slippage = slippage;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 3) strategy_entry("L", true);
        if (pine_bar_index() > 3)
            strategy_exit("X", "L", none, none, trail_points, trail_offset, none, none, {}, none, {}, profit, loss);
    }
};

// 300 bars whose prices are whole numbers of this step, around `middle`.
std::vector<Bar> chart(double middle, double step, int bars = 300) {
    std::vector<Bar> rows;
    for (int i = 0; i < bars; ++i) {
        const auto price = [&](int more) { return (std::llround(middle / step) + i * 37 % 101 + more) * step; };
        rows.push_back({price(3), price(9), price(0), price(5), 1, 1'893'456'000'000 + i * 60'000LL});
    }
    return rows;
}

int failures = 0;

// The words of the run on its price step, each code and hint. Empty if it says nothing.
std::string said(Script& script, const std::vector<Bar>& bars) {
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (script.last_run_status() != 0 || !script.last_error().empty()) return "the run ends with " + script.last_error();
    std::string words;
    for (const auto& one : live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script))).items) {
        const auto code = one.at("code").text();
        if (code.rfind("price_step", 0) == 0) words += (words.empty() ? "" : " | ") + code + ": " + one.at("args").at("hint").text();
    }
    return words;
}

void expect(const char* name, Script& script, const std::vector<Bar>& bars, const std::string& wanted) {
    const auto got = said(script, bars);
    if (got == wanted) return;
    ++failures;
    std::cerr << "FAIL " << name << "\n  wanted: " << wanted << "\n  got:    " << got << "\n  all warnings: "
              << strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)) << '\n';
}

void nobody_named_it() {
    const auto future = chart(23450, 1), quarters = chart(6100, 0.25), euro = chart(1.085, 0.00001);
    const std::string code = "price_step_not_given: ";
    {
        Script script;
        script.loss = 50;
        script.profit = 100;
        expect("a future in whole points, loss=50", script, future,
               code + nobody + ": `loss=50` is 0.5 here." + multiple("1"));
    }
    {
        Script script;
        script.trail_points = 7;
        script.trail_offset = 3;
        expect("a future in quarters, a trailing stop", script, quarters,
               code + nobody + ": `trail_points=7` is 0.07 here." + multiple("0.25"));
    }
    {
        Script script(2);
        script.loss = 50;
        expect("a share at 612 in whole dollars, slippage", script, chart(612, 1),
               code + nobody + ": `slippage=2` is 0.02 here." + multiple("1"));
    }
    {
        Script script;
        expect("a future in whole points, no distance", script, future, code + nobody + all_of_them + multiple("1"));
    }
    {
        // The first price has a digit less than the others.
        Script script;
        script.profit = 30;
        auto rows = euro;
        rows[50].open = 1.085;
        rows[50].low = 1.08499;
        expect("a currency whose first price ends with a nought", script, rows, code + nobody
               + ": `profit=30` is 0.3 here." + lie_between("a third", "1.085") + multiple("0.00001") + goes);
    }
    {
        Script script;
        expect("a coin far below a cent", script, chart(0.00001234, 0.00000001), code + nobody + all_of_them
               + lie_between("a third", "0.00001269") + multiple("0.00000001") + goes);
    }
    {
        Script script;
        expect("a bond in 32nds", script, chart(118, 0.03125), code + nobody + all_of_them
               + lie_between("a third", "119.09375") + multiple("0.03125") + goes);
    }
    {
        // Silver counts in 0.005, so half of its prices lie on a cent.
        Script script;
        expect("half a cent", script, chart(31, 0.005), code + nobody + all_of_them
               + lie_between("a third", "31.175") + multiple("0.005") + goes);
    }
    {
        // Adjusted for its dividends a share has six digits, on no step at all.
        Script script;
        script.loss = 50;
        auto rows = chart(187, 0.01);
        for (auto& bar : rows)
            for (double* price : {&bar.open, &bar.high, &bar.low, &bar.close}) *price = std::round(*price * 0.983412e6) / 1e6;
        expect("a share adjusted for dividends", script, rows, code + nobody + ": `loss=50` is 0.5 here."
               + lie_between("a third", "184.242238") + " Name your market's own step" + file
               + ", as its exchange gives it." + goes + adjusted);
    }
    {
        Script script;
        script.loss = 50;
        expect("a share on its cents, loss=50", script, chart(187, 0.01), code + nobody + ": `loss=50` is 0.5 here."
               " Name your market's own step" + file + ", as its exchange gives it, for example {\"mintick\": 0.25}." + goes);
    }
    {
        // A table is no step for a script: it has one for all prices.
        Script script;
        const double edges[] = {10, 100}, steps[] = {0.01, 0.1, 5};
        script.set_price_tick_table(edges, steps, 2);
        script.loss = 10;
        expect("a table of steps and no step", script, chart(1230, 5), code + "variable_tick_size gives a script no step,"
               " since it has one for all prices, today's: this run counts in steps of 0.01: `loss=10` is 0.1 here."
               + multiple("5", " beside the table"));
    }
}

void nothing_to_say() {
    {
        Script script;
        expect("a share on its cents", script, chart(187, 0.01), "");
    }
    {
        // A file of four-byte numbers has 5.309999942779541 for 5.31.
        Script script;
        auto rows = chart(187, 0.01);
        for (auto& bar : rows)
            for (double* price : {&bar.open, &bar.high, &bar.low, &bar.close}) *price = static_cast<float>(*price);
        expect("a share in four-byte numbers", script, rows, "");
    }
    {
        Script script;
        expect("too few bars", script, chart(23450, 1, 24), "");
    }
    {
        // Named, a step is right, whatever the prices show of a coarser one.
        Script script;
        script.set_syminfo_mintick(0.01);
        script.loss = 50;
        expect("a named step finer than the prices", script, chart(23450, 1), "");
    }
    {
        Script script;
        script.set_syminfo_metadata("pricescale", 100);
        script.set_syminfo_metadata("minmove", 25);
        script.loss = 50;
        expect("a step named by its two counts", script, chart(6100, 0.25), "");
    }
    {
        // Half of the prices lie beside it. Some shares have more than that at half a cent.
        Script script;
        script.set_syminfo_mintick(0.01);
        expect("a named step beside half of the prices", script, chart(31, 0.005), "");
    }
}

void named_too_coarse() {
    const std::string code = "price_step_too_coarse: The price step was given as ";
    {
        Script script;
        script.set_syminfo_mintick(0.01);
        script.loss = 50;
        expect("a currency in cents", script, chart(1.085, 0.00001), code + "0.01."
               + lie_between("two thirds", "1.08535") + multiple("0.00001") + adjusted);
    }
    {
        Script script;
        script.set_syminfo_metadata("pricescale", 100);
        script.set_syminfo_metadata("minmove", 1);
        expect("the same by its two counts", script, chart(1.085, 0.00001), code + "0.01."
               + lie_between("two thirds", "1.08535")
               + multiple("0.00001", file + ", in the place of pricescale and minmove") + adjusted);
    }
}

// Only the last 250 bars count: older ones can be adjusted for a split, or come from a time with another step.
void newest_bars() {
    const auto of = [](std::initializer_list<std::pair<double, int>> pieces) {
        std::vector<Bar> rows;
        for (const auto& [price, bars] : pieces)
            for (int i = 0; i < bars; ++i)
                rows.push_back({price, price, price, price, 1, 1'893'456'000'000 + static_cast<int>(rows.size()) * 60'000LL});
        return rows;
    };
    const auto words = "price_step_not_given: " + nobody + all_of_them + lie_between("a third", "1.085") + multiple("0.005") + goes;
    Script script;
    // Of the 1,000 prices of 250 bars 336 are more than a third, and 332 are not.
    expect("84 of the last 250 bars", script, of({{1.09, 900}, {1.085, 84}}), words);
    expect("83 of them", script, of({{1.09, 900}, {1.085, 83}}), "");
    // The first of 84 is the 250th from the end, and then the 251st.
    expect("the 250th from the end", script, of({{1.09, 700}, {1.085, 84}, {1.09, 166}}), words);
    expect("the 251st from the end", script, of({{1.09, 700}, {1.085, 84}, {1.09, 167}}), "");
    // 2,000 older bars that are adjusted for a split.
    expect("older bars beside the step", script, of({{0.128348, 2000}, {1.09, 249}, {1.08, 1}}), "");
}

// Each run tells of its own step, and a second one of the same program isn't told what the first one was.
void again() {
    Script script;
    const auto future = chart(23450, 1);
    script.loss = 50;
    expect("the first run", script, future, "price_step_not_given: " + nobody + ": `loss=50` is 0.5 here." + multiple("1"));
    script.set_syminfo_mintick(1);
    expect("the second one, with a step", script, future, "");
}
} // namespace

int main() {
    nobody_named_it();
    nothing_to_say();
    named_too_coarse();
    newest_bars();
    again();
    if (failures) return 1;
    std::cout << "26 runs: each says of its price step what it has to\n";
}
