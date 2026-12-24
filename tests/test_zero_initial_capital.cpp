#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

class FixedOrders : public source::PineStrategyHost {
public:
    explicit FixedOrders(double capital, double fee = 0) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = 0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "sample");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("first", true);
        if (bar == 1) strategy_close("first");
        if (bar == 2) {
            before_second = current_equity();
            strategy_entry("second", false);
        }
        if (bar == 3) strategy_close("second");
    }

    double before_second = std::numeric_limits<double>::quiet_NaN();
    using BacktestEngine::grossprofit_percent;
    using source::PineStrategyHost::grossloss_percent;
    using source::PineStrategyHost::max_drawdown_percent;
};

constexpr Bar bars[] = {
    {40, 40, 40, 40, 1,  60'000},
    {40, 40, 40, 40, 1, 120'000},
    {30, 30, 30, 30, 1, 180'000},
    {30, 30, 30, 30, 1, 240'000},
    {25, 25, 25, 25, 1, 300'000},
};

bool filled(const Trade& trade, const char* id, bool buy, int entry, int exit, double pnl) {
    // Ruling (a): "capital 0, both margins 0, a fixed size of 1: the run is accepted and trades"
    // docs/order-machine.md:246 "Otherwise the orders wait for the next open, including a margin call sent only now."
    // docs/order-machine.md:482 "Book market orders and stops at the point's price with adverse slippage in whole ticks."
    // docs/order-machine.md:841 "On historical bars every fill carries the chart bar's opening time, with or without the magnifier."
    if (trade.entry_id == id && trade.is_long == buy && trade.qty == 1
        && trade.entry_time == bars[entry].timestamp && trade.exit_time == bars[exit].timestamp
        && trade.entry_price == bars[entry].open && trade.exit_price == bars[exit].open
        && trade.pnl == pnl) return true;
    std::cerr << "FAIL: expected " << id << " long=" << buy << " quantity 1, "
              << bars[entry].open << " at " << bars[entry].timestamp << " to "
              << bars[exit].open << " at " << bars[exit].timestamp << ", result " << pnl
              << "; got " << trade.entry_id << " long=" << trade.is_long << " quantity "
              << trade.qty << ", " << trade.entry_price << " at " << trade.entry_time
              << " to " << trade.exit_price << " at " << trade.exit_time
              << ", result " << trade.pnl << '\n';
    return false;
}

bool check(double capital, double profit_pct, double loss_pct, double drawdown_pct) {
    FixedOrders host(capital);
    host.run(bars, 5, "1", "1");

    // (a) "an initial capital of 0 is accepted."
    // "With both margin settings at 0 no money test applies to an order, and a fixed size reads no equity, so such a run trades."
    if (host.last_run_status() || !host.last_error().empty() || host.initial_capital() != capital) {
        std::cerr << "FAIL: expected an accepted run with capital " << capital << ", got "
                  << host.initial_capital() << ", status " << host.last_run_status()
                  << ": " << host.last_error() << "; trades and report NOT COMPARED\n";
        return false;
    }

    // (b) "Equity may go below 0 and trading goes on."
    // "the same with a losing trade first, so equity goes below 0: the next entry is still taken and fills;"
    if (host.closed_trade_count() != 2) {
        std::cerr << "FAIL: capital " << capital << ", expected two closed trades, got "
                  << host.closed_trade_count() << "; fills and report NOT COMPARED\n";
        return false;
    }
    // docs/order-machine.md:586 "Equity is the initial capital plus closed results and the open result at the price here, less commissions paid."
    // The long returns 30 - 40. The short returns 30 - 25.
    if (!filled(host.get_trade(0), "first", true, 1, 2, -10)
        || host.before_second != capital - 10
        || !filled(host.get_trade(1), "second", false, 3, 4, 5)) {
        std::cerr << "FAIL: capital " << capital << ", expected a loss of 10 then a gain of 5"
                  << ", equity before the second entry " << host.before_second << " expected "
                  << capital - 10 << "; report NOT COMPARED\n";
        return false;
    }

    ReportC report{};
    host.fill_report(&report);
    const auto& m = report.metrics;
    const double percentages[] = {
        m.all.net_profit_pct, m.all.gross_profit_pct, m.all.gross_loss_pct,
        m.longs.net_profit_pct, m.longs.gross_profit_pct, m.longs.gross_loss_pct,
        m.shorts.net_profit_pct, m.shorts.gross_profit_pct, m.shorts.gross_loss_pct,
        m.equity.buy_hold_return_pct,
    };
    const double reported_drawdown = report.metrics.equity.max_equity_drawdown_pct;
    const int count = report.trades_len;
    host.free_report(&report);
    // docs/order-machine.md:845 "Read the report by trade number, exit row then entry row."
    if (count != host.trade_count()) {
        std::cerr << "FAIL: expected " << host.trade_count() << " report rows, got "
                  << count << "; percentages NOT COMPARED\n";
        return false;
    }
    // All ten divide by starting capital, even for a side with no wins or no losses.
    for (double value : percentages) {
        if (capital > 0 ? std::isfinite(value) : std::isnan(value)) continue;
        std::cerr << "FAIL: capital " << capital << ", expected "
                  << (capital > 0 ? "finite" : "NaN") << " report percentage, got " << value << '\n';
        return false;
    }
    // Net 5 - 10 = -5, profit 5, loss magnitude 10; multiplying by 100/1000 divides each by 10.
    if (capital > 0 && (percentages[0] != -0.5 || percentages[1] != 0.5 || percentages[2] != 1)) {
        std::cerr << "FAIL: expected account percentages -0.5, 0.5, 1, got "
                  << percentages[0] << ", " << percentages[1] << ", " << percentages[2] << '\n';
        return false;
    }
    // include/pineforge/pineforge.h:285 "Zero for a nonpositive peak."
    if (host.grossprofit_percent() != profit_pct || host.grossloss_percent() != loss_pct
        || host.max_drawdown_percent() != drawdown_pct || reported_drawdown != drawdown_pct) {
        std::cerr << "FAIL: capital " << capital << ", profit, loss and drawdown percentages "
                  << host.grossprofit_percent() << ", " << host.grossloss_percent() << ", "
                  << host.max_drawdown_percent() << " (report " << reported_drawdown
                  << "), expected " << profit_pct << ", " << loss_pct << ", " << drawdown_pct << '\n';
        return false;
    }
    return true;
}

class FeeOrders final : public FixedOrders {
public:
    FeeOrders(double capital, double fee, int fills) : FixedOrders(capital, fee), fills_(fills) {}
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar >= fills_) return;
        if (bar % 2 == 0) strategy_entry("unit", true);
        else strategy_close("unit");
    }
    using source::PineStrategyHost::max_runup_percent;
private:
    int fills_;
};

bool check_fees(double capital, double fee, int fills, double runup_pct, double drop, double drop_pct) {
    FeeOrders host(capital, fee, fills);
    Bar path[7]{};
    for (int i = 0; i <= fills; ++i)
        path[i] = {100, 100, 100, 100, 1, (i + 1) * 60'000};
    // With the last unit still open, let the price fall after the last fill.
    if (fills % 2) path[fills].low = path[fills].close = 96;
    host.run(path, fills + 1, "1", "1");
    if (host.last_run_status() || !host.last_error().empty()
        || host.closed_trade_count() != static_cast<std::size_t>(fills / 2)
        || host.live_position_size() != fills % 2) {
        std::cerr << "FAIL: expected " << fills / 2 << " closed and " << fills % 2 << " open, got "
                  << host.closed_trade_count() << " and " << host.live_position_size()
                  << ": " << host.last_error() << "; extremes NOT COMPARED\n";
        return false;
    }
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    host.free_report(&report);
    if (host.max_runup_percent() == runup_pct && e.max_equity_runup_pct == runup_pct
        && e.max_equity_runup == 0 && e.max_equity_drawdown == drop
        && e.max_equity_drawdown_pct == drop_pct) return true;
    std::cerr << "FAIL: capital " << capital << ", fee " << fee << ", expected run-up 0 ("
              << runup_pct << "%), drawdown " << drop << " (" << drop_pct << "%), got "
              << e.max_equity_runup << " (" << e.max_equity_runup_pct << "%, script "
              << host.max_runup_percent() << "%), " << e.max_equity_drawdown << " ("
              << e.max_equity_drawdown_pct << "%)\n";
    return false;
}
} // namespace

int main() {
    // (c) "pin only the zero-base values item 2 found the head already gives as 0"
    // tests/test_pine_trade_samples.cpp:75 and include/pineforge/pineforge.h:285.
    const bool zero = check(0, 0, 0, 0);
    // (d) "a control: capital 1000 with the same trades; its values do not move by this change."
    // The gain is 5 and the loss is 10. The largest drop is 10 from a peak of 1000.
    const bool funded = check(1000, 0.5, 1, 1);
    // Six fees leave 70, 40, 10, -20, -50, -80. The drop is 100 - (-80) = 180, or 180%. Below zero
    // TradingView counts a new low as a part of the low before it (recorded): -30 / -20 = 150%.
    const bool below = check_fees(100, 30, 6, 150, 180, 180);
    // 0, -4, -8: from -4 to -8 is 100%, from 0 to -4 is none. Drop 8, peak 0 gives 0%.
    const bool from_zero = check_fees(0, 4, 2, 100, 8, 0);
    // 100, 70, 40: no rise; 60/100 = 60% down.
    const bool above = check_fees(100, 30, 2, 0, 60, 60);
    // Entry costs 4; the open loss 96 - 100 = -4 takes equity to -8 without a second fill.
    const bool open = check_fees(0, 4, 1, 0, 8, 0);
    return zero && funded && below && from_zero && above && open ? 0 : 1;
}
