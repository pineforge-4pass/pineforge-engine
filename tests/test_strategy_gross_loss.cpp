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
} // namespace

int main() {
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
