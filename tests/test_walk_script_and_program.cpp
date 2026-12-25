// SPDX-License-Identifier: Apache-2.0
// A C++ program that takes over the settings of a script trades like the script, fill by fill: the same
// units at the same prices in the same bars. Its host calculates and answers nothing else, and every
// word of NativeOrderRules is on, as in a script's run.
//
// Bars and orders come from a generator with a fixed start, so a run is the same everywhere. Both draw
// their orders at each calculation. If one of them calculates once more or once less, it draws other
// orders from there on, and the trades part. Nothing here is measured: the script's run is the measure
// for the program's.
//
// The last runs are on a chart of days that has the prices of the day itself. One of these days has no
// minute, so both go along its own four prices.
//
// Red before: a program had no words for a market order on the way of a bar, for the chart's own open
// and close and for orders at a price on the close. The last checks say that these runs see each of the
// three.
#include "order_rules_fixture.hpp"

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace order_rules_test;

namespace {

// What this engine draws is the same everywhere. What a distribution makes of it isn't.
struct Draw {
    std::mt19937 engine;

    int between(int low, int high) { return low + int(engine() % unsigned(high - low + 1)); }
    bool one_in(int count) { return between(1, count) == 1; }
};

// One hour, minute by minute around 100, and the same hour as bars of five minutes. Some of those open
// or close at a price that their minutes don't have. Or twelve days with five minutes each, three hours
// apart. The minutes of the day `quiet` are missing.
struct Tape {
    std::vector<Bar> minutes, chart;
    int quiet = -1;

    Tape(Draw& draw, bool days) {
        int last = 100;
        for (int i = 0; i < 60; ++i) {
            const int open = draw.one_in(3) ? last + draw.between(-3, 3) : last;
            const int back = open > 104 ? -2 : open < 96 ? 2 : 0;
            const int close = open + back + draw.between(-3, 3);
            const int high = std::max(open, close) + draw.between(0, 3);
            const int low = std::min(open, close) - draw.between(0, 3);
            minutes.push_back(ohlc(open, high, low, close));
            last = close;
        }
        for (std::size_t first = 0; first < minutes.size(); first += 5) {
            Bar bar = minutes[first];
            for (std::size_t i = first; i < first + 5; ++i) {
                bar.high = std::max(bar.high, minutes[i].high);
                bar.low = std::min(bar.low, minutes[i].low);
                bar.close = minutes[i].close;
            }
            if (draw.one_in(3)) bar.open += draw.between(-4, 4);
            if (draw.one_in(3)) bar.close += draw.between(-4, 4);
            bar.high = std::max({bar.high, bar.open, bar.close});
            bar.low = std::min({bar.low, bar.open, bar.close});
            chart.push_back(bar);
        }
        chart = order_rules_test::minutes(chart, days ? 24 * 60 : 5);
        if (!days) {
            minutes = order_rules_test::minutes(minutes);
            return;
        }
        for (std::size_t i = 0; i < minutes.size(); ++i)
            minutes[i].timestamp = chart[i / 5].timestamp + std::int64_t(i % 5) * 180 * minute;
        quiet = draw.between(1, 10);
        minutes.erase(minutes.begin() + quiet * 5, minutes.begin() + quiet * 5 + 5);
    }
};

// Up to two orders at each calculation: at market, with a limit, with a stop or with both. `told` gets
// a line for each.
Calls orders(unsigned seed, std::string* told = nullptr) {
    return [draw = Draw{std::mt19937(1000 + seed)}, count = 0, told](Sender& to, int bar) mutable {
        for (int left = draw.between(0, 2); left > 0; --left) {
            const int size = draw.between(1, 3);
            const int units = draw.one_in(2) ? size : -size;
            const int kind = draw.between(0, 3);
            const double limit = kind & 1 ? draw.between(92, 108) : none;
            const double stop = kind & 2 ? draw.between(92, 108) : none;
            const auto name = "order " + std::to_string(++count);
            to.order(name.c_str(), units, limit, stop);
            if (!told) continue;
            char line[96];
            std::snprintf(line, sizeof line, "  bar %d: %s, %+d units, limit %g, stop %g\n", bar, name.c_str(),
                          units, limit, stop);
            *told += line;
        }
    };
}

std::string played(const NativeRunSpec& setup, const std::vector<Bar>& bars, unsigned seed) {
    Program program(orders(seed));
    run_program(program, setup, bars);
    return text(program);
}

void show(const char* what, const std::vector<Bar>& bars) {
    std::printf("  %s:", what);
    for (const auto& bar : bars) std::printf(" %g/%g/%g/%g", bar.open, bar.high, bar.low, bar.close);
    std::printf("\n");
}

void the_same_fills() {
    struct {
        bool NativeOrderRules::*word;
        const char* name;
        int parted; // so many runs trade otherwise without it
    } words[]{{&NativeOrderRules::market_trades_on_the_way, "market_trades_on_the_way", 0},
              {&NativeOrderRules::chart_open_and_close_trade, "chart_open_and_close_trade", 0},
              {&NativeOrderRules::priced_orders_on_close, "priced_orders_on_close", 0}};
    bool shown = false;
    int in_the_quiet_day = 0;
    for (unsigned seed = 0; seed < 192; ++seed) {
        const bool days = seed >= 128;
        Setting setting;
        setting.config.calc_on_order_fills = (seed & 1) != 0;
        setting.config.process_orders_on_close = (seed & 2) != 0;
        setting.config.slippage = (seed & 4) != 0 ? 1 : 0;
        Draw draw{std::mt19937(seed)};
        const Tape tape(draw, days);
        if (days || (seed & 8) != 0) {
            setting.chart = days ? "1D" : "5";
            setting.own = tape.chart;
        }
        std::string told;
        Script script(setting, orders(seed, &told));
        run_script(script, setting, tape.minutes);
        const auto expected = text(script);
        auto setup = taken_over(script, setting, tape.minutes);
        const auto& input = setting.own.empty() ? tape.minutes : setting.own;
        const auto got = played(setup, input, seed);
        CHECK(!expected.empty() && got == expected);
        in_the_quiet_day += days && expected.find(" " + std::to_string(tape.quiet) + ":") != std::string::npos;
        if (got != expected && !std::exchange(shown, true)) {
            std::printf(" run %u%s%s%s, bars of %s\n  the script : %s\n  the program: %s\n%s", seed,
                        setting.config.calc_on_order_fills ? ", calculates on fills" : "",
                        setting.config.process_orders_on_close ? ", trades on the close" : "",
                        setting.config.slippage != 0 ? ", slippage 1" : "", setting.chart, expected.c_str(),
                        got.c_str(), told.c_str());
            show("the minutes", tape.minutes);
            if (!setting.own.empty()) show("the chart", setting.own);
        } else if (got != expected) {
            std::printf(" run %u parts, too\n", seed);
        }
        if (got != expected) continue; // it parts with every word on, so it says nothing of one of them
        for (auto& row : words) {
            setup.order_rules.*row.word = false;
            row.parted += played(setup, input, seed) != expected;
            setup.order_rules.*row.word = true;
        }
    }
    for (const auto& row : words) {
        std::printf(" %d runs trade otherwise without %s\n", row.parted, row.name);
        CHECK(row.parted > 0);
    }
    std::printf(" %d runs trade in the day without a minute\n", in_the_quiet_day);
    CHECK(in_the_quiet_day > 0);
}

}  // namespace

int main() {
    test("the same fills", the_same_fills);
    std::printf("test_walk_script_and_program: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
