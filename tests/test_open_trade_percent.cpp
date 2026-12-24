// SPDX-License-Identifier: Apache-2.0
// The three percentages that a script reads for an open trade, to the last bit. TradingView's own
// numbers give the rule, for a fee in percent, per order and per contract, long and short. The
// prices here are made up.
//
// Red before: the return took off the fee of the entry before that of the close. The best and the
// worst counted for one unit, with all digits of its fee, whatever the symbol declares.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.01;
// Three units pay 7 for their order, and two of them have paid 4.666666667 of it. An order that
// closes them pays 7 again.
constexpr double fee = 7, fee_of_two = 4.666666667;
constexpr int bars_of_run = 24, first_close = 10;
int reads = 0, failures = 0;

// The best and the worst count for so many units, and these have paid that much of the 7.
struct Smallest { bool declared; double units, paid; };

struct Script final : source::PineStrategyHost {
    const bool buy;
    const Smallest smallest;
    double price = none, high = none, low = none; // at the entry, and since then

    Script(bool buy, const Smallest& smallest) : buy(buy), smallest(smallest) {
        source::PineStrategyConfig config;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        if (smallest.declared) set_syminfo_metadata("mincontract", smallest.units);
    }

    void on_source_bar(const Bar& bar) override {
        const int at = pine_bar_index();
        if (at == 0) strategy_entry("A", buy, none, none, 3);
        if (at == 0) return;
        if (at == 1) price = high = low = bar.open;
        high = std::max(high, bar.high);
        low = std::min(low, bar.low);
        if (at <= first_close) compare(at, bar.close, 3, fee);
        else compare(at, bar.close, 2, fee_of_two);
        if (at == first_close) strategy_close("A", "", 1);
    }

    void compare(int bar, double close, double units, double paid) const {
        // First the fee of the close, then that of the entry.
        same("profit", bar, open_trade_profit_percent(0), percent(close, units, fee, paid));
        // Nothing is closed at the best and the worst.
        const auto at = [&](double to) { return percent(to, smallest.units, 0, smallest.paid); };
        same("run-up", bar, open_trade_max_runup_percent(0), std::max(at(buy ? high : low), 0.0));
        same("drawdown", bar, open_trade_max_drawdown_percent(0), std::max(-at(buy ? low : high), 0.0));
    }

    double percent(double to, double units, double closing, double paid) const {
        const double entry = price * units, now = to * units;
        return ((buy ? now - entry : entry - now) - closing - paid) / (entry + paid) * 100;
    }

    void same(const char* what, int bar, double got, double expected) const {
        ++reads;
        if (got == expected) return;
        ++failures;
        std::fprintf(stderr, "%s, smallest quantity %g, bar %d, %s percent: expected %.17g, got %.17g\n",
                     buy ? "long" : "short", smallest.units, bar, what, expected, got);
    }
};

std::vector<Bar> made_up_bars() {
    std::vector<Bar> bars;
    for (int i = 0, last = 10'000; i < bars_of_run; ++i) {
        const int close = 9'250 + i * 377 % 1'501;
        const int high = std::max(last, close) + i * 53 % 97, low = std::min(last, close) - i * 71 % 89;
        bars.push_back({last * tick, high * tick, low * tick, close * tick, 1,
                        1'704'067'200'000LL + i * 60'000LL});
        last = close;
    }
    return bars;
}
} // namespace

int main() {
    const auto bars = made_up_bars();
    // Without a declaration they count for one unit. Each share has ten digits.
    for (const Smallest& smallest : {Smallest{true, 0.0001, 0.0002333333333}, Smallest{false, 1, 2.333333333}}) {
        for (const bool buy : {true, false}) {
            Script script(buy, smallest);
            script.run(bars.data(), bars_of_run);
            if (script.last_error().empty() && script.trade_count() == 1) continue;
            std::fprintf(stderr, "NOT COMPARED: expected one closed trade, got %d (%s)\n",
                         script.trade_count(), script.last_error().c_str());
            return 1;
        }
    }
    const int expected = 2 * 2 * 3 * (bars_of_run - 1);
    if (reads != expected) {
        std::fprintf(stderr, "NOT COMPARED: expected %d reads, got %d\n", expected, reads);
        return 1;
    }
    std::printf("%d of %d percentages are right\n", reads - failures, reads);
    return failures ? 1 : 0;
}
