// SPDX-License-Identifier: Apache-2.0
// A trade of a converted script can lose more than a double holds. No sum of money with that trade has a
// value in the report, but the average returns have one: the trade counts and adds nothing, and the
// largest returns pass it over. TradingView's report does the same (recorded; the fees here are made up).
//
// Red before: the averages and the largest loss in percent had no value either.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

int failures = 0;

void expect(const std::string& what, double got, double expected) {
    if (got == expected || (std::isnan(got) && std::isnan(expected))) return;
    std::cerr << "FAIL " << what << ": expected " << expected << ", got " << got << '\n';
    ++failures;
}
void require(bool met, const std::string& what) {
    if (!met) throw std::runtime_error(what + "; NOT COMPARED");
}

// Opens a trade of each size, long above 0 and short below, and closes it one price later. An order
// trades at the next price and pays `fee` for each unit.
struct Script final : source::PineStrategyHost {
    std::vector<double> sizes;

    Script(double fee, std::vector<double> trades) : sizes(std::move(trades)) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = fee;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar&) override {
        const auto bar = static_cast<std::size_t>(pine_bar_index());
        if (bar / 2 >= sizes.size()) return;
        const double size = sizes[bar / 2];
        if (bar % 2 == 0) strategy_entry("A", size > 0, none, none, std::abs(size));
        else strategy_close("A");
    }
};

struct Report {
    ReportC data{};
    Report(Script& run, const std::vector<double>& prices) {
        std::vector<Bar> bars;
        for (const double price : prices)
            bars.push_back({price, price, price, price, 1,
                            1'736'121'600'000 + static_cast<std::int64_t>(bars.size()) * 60'000});
        run.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        require(run.last_error().empty() && run.closed_trade_count() == run.sizes.size(),
                std::to_string(run.closed_trade_count()) + " closed trades. " + run.last_error());
        run.fill_report(&data);
    }
    ~Report() { BacktestEngine::free_report(&data); }
};

// A group of trades that all lost: their number, the average return and the largest loss in percent.
void compare(const std::string& name, const pf_trade_stats_t& got, int trades, double average, double largest) {
    expect(name + ": trades", got.num_trades, trades);
    expect(name + ": losers", got.num_losses, trades);
    expect(name + ": average return", got.avg_trade_pct, average);
    expect(name + ": average loss in percent", got.avg_loss_pct, -average);
    expect(name + ": largest loss in percent", got.largest_loss_pct, largest);
    expect(name + ": net profit", got.net_profit, none);
    expect(name + ": gross loss", got.gross_loss, none);
    expect(name + ": fees paid", got.commission_paid, none);
    expect(name + ": average trade", got.avg_trade, none);
    expect(name + ": average loss", got.avg_loss, none);
    expect(name + ": largest loss", got.largest_loss, none);
}

void losses_beyond_a_double() {
    // One unit pays 1e300 at either end. Beside that its price of 100 is nothing: -2e300 of 1e300 is -200 %.
    // 1e8 units pay 1e308 twice, which together is too much. 2e8 units pay too much at the entry alone.
    Script run(1e300, {1, 1e8, 1, -2e8, 1});
    const Report report(run, std::vector<double>(11, 100));
    const auto& groups = report.data.metrics;
    compare("all", groups.all, 5, -120, 200);       // 3 * -200 / 5
    compare("longs", groups.longs, 4, -150, 200);   // 3 * -200 / 4
    compare("shorts", groups.shorts, 1, 0, none);
    for (const int i : {0, 1, 2, 3, 4})
        expect("return of trade " + std::to_string(i + 1), report.data.trades[i].pnl_pct, i % 2 ? none : -200);
}

// From 1 to 1e308 the profit is a number, and only the return is too large as a percentage. The trade
// has one all the same, so the average that lacks it has no value.
void return_beyond_a_double() {
    Script run(0, {1});
    const Report report(run, {1, 1, 1e308});
    const auto& all = report.data.metrics.all;
    expect("a large profit: winners", all.num_wins, 1);
    expect("a large profit: has a value", std::isfinite(all.net_profit), true);
    expect("a large profit: average return", all.avg_trade_pct, none);
    expect("a large profit: average gain in percent", all.avg_win_pct, none);
}
}  // namespace

int main() {
    for (const auto part : {&losses_beyond_a_double, &return_beyond_a_double}) {
        try {
            part();
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << error.what() << '\n';
            ++failures;
        }
    }
    return failures ? 1 : 0;
}
