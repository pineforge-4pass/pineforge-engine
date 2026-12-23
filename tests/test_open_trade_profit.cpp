// SPDX-License-Identifier: Apache-2.0
// What a script reads as the profit of an open trade: the trade's move, less the fee it paid at
// its entry, less the fee of an order that would close it alone at this bar's close. This is
// recorded on TradingView for every row of the table in main(). The prices are made up, and the
// short side mirrors the long side.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
int failures = 0;

std::string text(const std::vector<double>& numbers) {
    std::string all;
    for (const double number : numbers) {
        char word[32];
        std::snprintf(word, sizeof word, " %.10g", number);
        all += word;
    }
    return all;
}

void expect(const std::string& where, const std::string& expected, const std::string& got) {
    if (got == expected) return;
    ++failures;
    std::fprintf(stderr, "%s: expected%s, got%s\n", where.c_str(), expected.c_str(), got.c_str());
}

struct Script final : source::PineStrategyHost {
    using Calls = std::function<void(Script&, int bar)>;
    const bool buy;
    const Calls calls; // at each bar's close

    Script(bool buy, CommissionType fee, double value, int slippage, Calls calls)
        : buy(buy), calls(std::move(calls)) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        config.commission_type = static_cast<int>(fee);
        config.commission_value = value;
        config.slippage = slippage;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override { calls(*this, pine_bar_index()); }

    double profit_of(int trade) const { return open_trade_profit(trade); }
    double profit_of_all() const { return open_profit(current_bar_.close); }
};

// The open and the close of each bar, as the long script sees them.
void play(Script& script, double mirror, const std::vector<std::pair<double, double>>& moves,
          const std::string& where) {
    const auto side = [&](double price) { return script.buy ? price : 2 * mirror - price; };
    std::vector<Bar> bars;
    for (const auto& move : moves) {
        const double open = side(move.first), close = side(move.second);
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        1'704'067'200'000LL + static_cast<long long>(bars.size()) * 60'000LL});
    }
    script.run(bars.data(), static_cast<int>(bars.size()));
    if (!script.last_error().empty()) expect(where, " no error", ' ' + script.last_error());
}

struct Row {
    const char* fee;
    CommissionType kind;
    double value;
    int slippage;                     // in ticks of 0.01
    std::vector<double> bought, sold; // A and B, then both again after one unit of A is closed
};

// A holds 3 units from 40 and B 2 units from 42. The price stands at 45.
void two_trades(const Row& row, bool buy) {
    std::vector<double> seen;
    Script script(buy, row.kind, row.value, row.slippage, [&](Script& s, int bar) {
        if (bar >= 2)
            for (const int trade : {0, 1}) seen.push_back(s.profit_of(trade));
        if (bar == 0) s.strategy_entry("A", s.buy, none, none, 3);
        if (bar == 1) s.strategy_entry("B", s.buy, none, none, 2);
        if (bar == 2) s.strategy_close("A", "", 1);
    });
    const std::string where = std::string(buy ? "long, " : "short, ") + row.fee;
    play(script, 45, {{40, 40}, {40, 42}, {42, 45}, {45, 45}}, where);
    expect(where, text(buy ? row.bought : row.sold), text(seen));
}

// One unit from 100, at 1 percent a side. The script closes it once the number it reads is above
// zero, and the next bar's open fills. The position's profit has no fee inside, so it is above
// zero at 100.5. The trade's profit is still below zero at 101.5, by 0.515, and above at 102.5.
void close_in_profit(bool buy, bool all, double closed_at) {
    Script script(buy, CommissionType::PERCENT, 1, 0, [all](Script& s, int bar) {
        if (bar == 0) s.strategy_entry("A", s.buy, none, none, 1);
        if ((all ? s.profit_of_all() : s.profit_of(0)) > 0) s.strategy_close("A");
    });
    const std::string where = std::string(buy ? "long" : "short") + ", closed once the "
        + (all ? "position" : "trade") + " is in profit";
    play(script, 100, {{100, 100}, {100, 100.5}, {101, 101.5}, {102, 102.5}, {103, 103}}, where);
    expect(where, text({closed_at}),
           text({script.trade_count() == 1 ? script.get_trade(0).exit_price : none}));
}
} // namespace

int main() {
    const Row rows[] = {
        {"1 percent", CommissionType::PERCENT, 1, 0, {12.45, 4.26, 8.3, 4.26}, {12.15, 4.14, 8.1, 4.14}},
        // Each trade would pay a whole fee to close. The rest of A keeps 2 of the 3 that A paid.
        {"3 per order", CommissionType::CASH_PER_ORDER, 3, 0, {9, 0, 5, 0}, {9, 0, 5, 0}},
        {"0.5 per contract", CommissionType::CASH_PER_CONTRACT, 0.5, 0, {12, 4, 8, 4}, {12, 4, 8, 4}},
        // The entries slip by 0.4. The price that the closing fee is taken from doesn't.
        {"1 percent with slippage", CommissionType::PERCENT, 1, 40,
         {11.238, 3.452, 7.492, 3.452}, {10.962, 3.348, 7.308, 3.348}},
    };
    for (const bool buy : {true, false}) {
        for (const Row& row : rows) two_trades(row, buy);
        close_in_profit(buy, true, buy ? 101 : 99);
        close_in_profit(buy, false, buy ? 103 : 97);
    }
    if (!failures) std::puts("PASS");
    return failures ? 1 : 0;
}
