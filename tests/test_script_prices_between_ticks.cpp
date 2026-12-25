// SPDX-License-Identifier: Apache-2.0
// A script's prices stay on its tick, whatever grid a program chooses. These are bars of
// test_native_prices_between_ticks. The levels go to the tick farther from the market, a
// print counts at its nearest tick, and a trail keeps the raw best (docs/order-machine.md,
// "Prices on ticks").
//
// The tick is 0.25. A row counts from 100 as a buy sees it. Every row runs as both.
#include "native_current_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <optional>
#include <string>

using namespace r4_test;

namespace {

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Row {
    const char* name;
    double limit, stop;
    double open, high, low, close; // the bar behind the call
    std::optional<double> price;
};

const Row rows[] = {
    {"a market order", none, none, 0.10, 0.10, 0.10, 0.10, 0.00},
    // The stop stands at 100.50.
    {"a stop", none, 0.30, 0, 0.60, 0, 0.60, 0.50},
    {"a stop one price short", none, 0.50, 0, 0.40, 0, 0.40, 0.50},
    // The limit stands at 99.50.
    {"a limit", -0.30, none, 0, 0, -0.40, -0.40, -0.50},
    {"a limit just touched", -0.30, none, 0, 0, -0.35, -0.35, std::nullopt},
};

struct Script final : source::PineStrategyHost {
    std::function<void(Script&)> first;

    Script() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) first(*this);
    }
    void play(double side, double open, double high, double low, double close) {
        const auto at = [side](double distance) { return 100 + side * distance; };
        const double one = at(high), two = at(low);
        const Bar bars[] = {{100, 100, 100, 100, 1, T},
                            {at(open), std::max(one, two), std::min(one, two), at(close), 1, T + 60000}};
        run(bars, 2);
        CHECK(last_error().empty() && last_run_status() == 0);
    }
    const pineforge::detail::LotBook& lots() const { return pyramid_entries_; }
};

void entry(double side, const Row& row) {
    Script script;
    const auto level = [side](double distance) { return 100 + side * distance; };
    script.first = [&](Script& s) {
        s.strategy_entry("order", side > 0, level(row.limit), level(row.stop), 1);
    };
    script.play(side, row.open, row.high, row.low, row.close);
    REQUIRE(script.lots().size() == (row.price ? 1u : 0u));
    if (row.price) near(script.lots()[0].price, 100 + side * *row.price);
}

// From the best of 100.90 it is 0.50 to 100.40, and the stop goes down to 100.25.
void trail(double side) {
    Script script;
    script.first = [side](Script& s) {
        s.strategy_entry("held", side > 0, none, none, 1);
        s.strategy_exit("trail", "held", none, none, /*trail_points=*/1, /*trail_offset=*/2);
    };
    script.play(side, 0, 0.90, 0, 0);
    REQUIRE(script.trade_count() == 1);
    near(script.get_trade(0).entry_price, 100);
    near(script.get_trade(0).exit_price, 100 + side * 0.25);
}

} // namespace

int main() {
    for (const double side : {1., -1.}) {
        for (const auto& row : rows) {
            const std::string label = std::string(side > 0 ? "buy, " : "sale, ") + row.name;
            test(label.c_str(), [&] { entry(side, row); });
        }
        test(side > 0 ? "a long's trail" : "a short's trail", [&] { trail(side); });
    }
    std::printf("test_script_prices_between_ticks: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
