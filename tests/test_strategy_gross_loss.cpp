// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <iostream>

namespace {
using namespace pineforge;

struct Script final : source::PineStrategyHost {
    double amount = -1, percent = -1;

    explicit Script(double capital) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        amount = gross_loss();
        percent = grossloss_percent();
        const int i = pine_bar_index();
        if (i == 0 || i == 2 || i == 4) strategy_entry("L", true);
        if (i == 1 || i == 3 || i == 5) strategy_close("L");
    }

    bool check(const char* stage, int losses, int held, double loss, double pct) const {
        ReportC report{};
        fill_report(&report);
        const auto all = report.metrics.all;
        free_report(&report);
        if (last_run_status() || !last_error().empty() || all.num_wins != 1
            || all.num_losses != losses || live_position_size() != held) {
            std::cerr << stage << " NOT COMPARED: status " << last_run_status() << "/0 error '"
                      << last_error() << "'/'' wins " << all.num_wins << "/1 losses "
                      << all.num_losses << '/' << losses << " held " << live_position_size()
                      << '/' << held << '\n';
            return false;
        }
        if (amount == loss && percent == pct && !std::signbit(amount) && !std::signbit(percent)
            && amount == all.gross_loss
            && (initial_capital() == 0 ? std::isnan(all.gross_loss_pct) : percent == all.gross_loss_pct)) return true;
        std::cerr << stage << " FAIL: script " << amount << " (" << percent << "%), report "
                  << all.gross_loss << " (" << all.gross_loss_pct << "%), expected "
                  << loss << " (" << pct << "%), report percent empty at zero capital\n";
        return false;
    }
};

struct FourTrades final : source::PineStrategyHost {
    FourTrades() {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.commission_value = 0;
        config.slippage = 0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
            case 0: strategy_entry("T1", true); break;
            case 1: strategy_close("T1"); break;
            case 2: strategy_entry("T2", true); break;
            case 3: strategy_close("T2"); break;
            case 4: strategy_entry("T3", false); break;
            case 5: strategy_close("T3"); break;
            case 6: strategy_entry("T4", false); break;
            case 7: strategy_close("T4"); break;
        }
    }

    bool check() const {
        if (last_run_status() || !last_error().empty() || trade_count() != 4
            || count_wintrades() != 2 || count_losstrades() != 2) {
            std::cerr << "four trades NOT COMPARED: status " << last_run_status()
                      << "/0 error '" << last_error() << "'/'' trades " << trade_count()
                      << "/4 wins " << count_wintrades() << "/2 losses " << count_losstrades() << "/2\n";
            return false;
        }
        constexpr double pnl[] = {20, -10, 10, -15};
        for (int i = 0; i < 4; ++i) {
            const auto trade = get_trade(i);
            if (trade.is_long != (i < 2) || trade.pnl != pnl[i]) {
                std::cerr << "trade " << i << " NOT COMPARED: long " << trade.is_long
                          << '/' << (i < 2) << " profit " << trade.pnl << '/' << pnl[i] << '\n';
                return false;
            }
        }
        // Gross loss adds the magnitudes of the two losing trades.
        if (gross_profit() == 30 && gross_loss() == 25 && net_profit() == 5) return true;
        std::cerr << "four trades FAIL: profit " << gross_profit() << "/30 loss "
                  << gross_loss() << "/25 net " << net_profit() << "/5\n";
        return false;
    }
};
} // namespace

int main() {
    const Bar four_trades[] = {
        {100, 105, 95, 100, 50, 60000},   {100, 125, 98, 120, 50, 120000},
        {120, 125, 118, 120, 50, 180000}, {120, 122, 108, 110, 50, 240000},
        {110, 115, 108, 110, 50, 300000}, {110, 112, 98, 100, 50, 360000},
        {100, 105, 98, 100, 50, 420000},  {100, 118, 98, 115, 50, 480000},
    };
    FourTrades sequence;
    sequence.run(four_trades, 8, "1", "1");
    if (!sequence.check()) return 1;

    // One unit, next-open fills. Rule 17 charges 2 on entry and 2 on exit.
    constexpr double prices[] = {100, 100, 114, 100, 94, 100, 84};
    Bar bars[7];
    for (int i = 0; i < 7; ++i) {
        const double p = prices[i];
        bars[i] = {p, p, p, p, 1, 1704067200000LL + i * 60000};
    }
    Script mixed(400);
    if (!mixed.stream_begin(bars, 6, "1", "1")) {
        std::cerr << "open NOT COMPARED: stream_begin false/true: " << mixed.last_error() << '\n';
        return 1;
    }
    // 114 - 100 - 4 = +10 is a win. 94 - 100 - 4 = -10 is a loss.
    // The third lot has paid only its entry: 10 + 2 = 12; 12 / 400 * 100 = 3%.
    if (!mixed.check("open", 1, 1, 12, 3)) return 1;
    if (!mixed.stream_push_bar(bars[6]) || !mixed.stream_end()) {
        std::cerr << "close NOT COMPARED: stream completion false/true: " << mixed.last_error() << '\n';
        return 1;
    }
    // 84 - 100 - 4 = -20 replaces that entry charge: 10 + 20 = 30; 30 / 400 * 100 = 7.5%.
    if (!mixed.check("closed", 2, 0, 30, 7.5)) return 1;

    Script winner(400);
    winner.run(bars, 3, "1", "1");
    // Only the +10 has closed. No paid open fee: 0 loss, 0 / 400 * 100 = +0%.
    if (!winner.check("winner", 0, 0, 0, 0)) return 1;

    Script zero(0);
    zero.run(bars, 7, "1", "1");
    // Fixed units and zero margins give the same 10 + 20; zero capital gives
    // +0% in the script. The report has no percentage of zero capital.
    return zero.check("zero capital", 2, 0, 30, 0) ? 0 : 1;
}
