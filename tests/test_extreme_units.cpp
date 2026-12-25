// SPDX-License-Identifier: Apache-2.0
// Target: the last digit of a script's largest gain and loss. TradingView works both out for the
// smallest quantity the symbol trades, which bears its share of the entry fee, and takes them as
// often as the trade holds it (docs/pages/pine-to-native.md, strategy.closedtrades.max_runup()).
// The prices here are made up.
//
// Red before: both were worked out for one unit, and an amount that ends on a half in the eleventh
// digit could go to the other side. So could it for a quantity of 0.0001 while the quotient of the
// two doubles said how often the trade holds it. That is a whole number, and the quotient of 33.3
// and 0.0001 lies a last bit below it.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double start = 10'000; // where every trade opens and closes
constexpr int trades = 40, bars_of_trade = 3;
int failures = 0;

// Moves that end on a quarter and sizes with an odd third decimal: between 100,000 and 1,000,000
// their products have a 5 as the eleventh and last digit.
double up(int trade) { return 100.25 + 1.5 * trade; }
double down(int trade) { return 300.75 + 0.5 * trade; }
double whole(int trade) { return (1'234'567 + 2'222 * trade) * 0.001; }
double part(int trade) { return (1'000'003 + 1'110 * trade) * 0.001; }

struct Script final : source::PineStrategyHost {
    const bool buy;
    const double fee, each; // of an order; the units that a gain and a loss are worked out for
    double opened = 0;      // the size the trade began with; without a declared step an order is cut
    int reads = 0, apart = 0;

    Script(bool buy, double fee, double step) : buy(buy), fee(fee), each(step ? step : 1) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000'000;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.25);
        if (step) set_syminfo_metadata("qty_step", step);
    }

    // Each order trades at the next open. The first of the three bars moves the price up and down.
    void on_source_bar(const Bar&) override {
        const int trade = pine_bar_index() / bars_of_trade;
        switch (pine_bar_index() % bars_of_trade) {
        case 0:
            if (trade) closed(trade - 1, 2 * trade - 1);
            if (trade < trades) strategy_entry("A", buy, none, none, whole(trade));
            break;
        case 1:
            opened = std::abs(open_trade_size(0));
            open(trade);
            strategy_close("A", "", part(trade));
            break;
        default:
            closed(trade, 2 * trade);
            open(trade);
            strategy_close("A");
        }
    }

    void open(int trade) {
        compare("open", trade, open_trade_size(0), open_trade_max_runup(0), open_trade_max_drawdown(0));
    }
    void closed(int trade, int row) {
        compare("closed", trade, closed_trade_size(row), closed_trade_max_runup(row), closed_trade_max_drawdown(row));
    }

    // What a trade has won or lost with its entry fee: worked out for `of` units, and taken so many times.
    double amount(double move, double paid, double of, double times) const {
        const double share = order_action::commission_share(order_action::commission_basis(fee, opened), of);
        return order_action::rounded_money((move * of + paid * share) * times);
    }

    void compare(const char* kind, int trade, double size, double gain, double loss) {
        const double units = std::abs(size), times = each == 1 ? units : std::round(units / each);
        // The form to tell from this one: for another quantity, or at 0.0001 with the quotient itself.
        const double other = each == 0.0001 ? each : each == 1 ? 0.001 : 1;
        const double best = buy ? up(trade) : down(trade), worst = buy ? down(trade) : up(trade);
        same(kind, trade, "gain", gain, amount(best, -1, each, times));
        same(kind, trade, "loss", loss, amount(worst, 1, each, times));
        apart += amount(best, -1, each, times) != amount(best, -1, other, units / other);
        apart += amount(worst, 1, each, times) != amount(worst, 1, other, units / other);
    }

    void same(const char* kind, int trade, const char* what, double got, double expected) {
        ++reads;
        if (got == expected) return;
        ++failures;
        std::fprintf(stderr, "%s, fee %g, for %g units: %s of %s trade %d: expected %.17g, got %.17g\n",
                     buy ? "long" : "short", fee, each, what, kind, trade, expected, got);
    }
};

std::vector<Bar> made_up_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i <= trades * bars_of_trade; ++i) {
        const bool moves = i % bars_of_trade == 1;
        const int trade = i / bars_of_trade;
        bars.push_back({start, start + (moves ? up(trade) : 0), start - (moves ? down(trade) : 0), start, 1,
                        1'704'067'200'000LL + i * 60'000LL});
    }
    return bars;
}
} // namespace

int main() {
    const auto bars = made_up_bars();
    for (const double step : {0.001, 0.0001, 0.0}) {
        int apart = 0; // with a fee the two forms hardly ever part, so the four runs are asked together
        for (const double fee : {0.0, 7.0}) {
            for (const bool buy : {true, false}) {
                Script script(buy, fee, step);
                script.run(bars.data(), static_cast<int>(bars.size()));
                // Two sales a trade, each read once as a closed row, and the open trade before each.
                if (!script.last_error().empty() || script.reads != 8 * trades) {
                    std::fprintf(stderr, "NOT COMPARED: %d reads (%s)\n", script.reads, script.last_error().c_str());
                    return 1;
                }
                apart += script.apart;
            }
        }
        if (!apart) {
            std::fprintf(stderr, "NOT COMPARED: for a step of %g no read tells the two forms apart\n", step);
            return 1;
        }
    }
    if (failures) std::fprintf(stderr, "%d failures\n", failures);
    return failures ? 1 : 0;
}
