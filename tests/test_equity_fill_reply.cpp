// Derived from rule 25's looks, rule 2's second round and rule 3's calculation on fills.
#include "equity_runup_fixture.hpp"

namespace {
using namespace equity_runup;

struct Reply final : source::PineStrategyHost {
    int calculations = 0;
    double rise = 0;
    double drop = 0;

    Reply() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.pyramiding = 2;
        config.calc_on_order_fills = true;
        config.slippage = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        if (calculations == 0) strategy_entry("first", true, 95);
        if (calculations == 1) {
            require(live_position_size() == 1 && open_trade_entry_price(0) == 95);
            strategy_entry("reply", true);
        }
        if (calculations == 2) {
            require(live_position_size() == 2 && open_trade_entry_price(1) == 96);
            rise = max_runup_;
            drop = max_drawdown_;
        }
        ++calculations;
    }
};
}

int main() {
    Reply host;
    Tape tape{true, {}};
    tape.flat(100);
    // High first, then the limit at the low. The next halt after the
    // reply is 98, with both units still held.
    tape.bar(100, 101, 95, 98);
    host.run(tape.rows.data(), 2);
    require(host.last_error().empty() && host.calculations == 3);
    require(host.rise == 5 && host.drop == 0);
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    BacktestEngine::free_report(&report);
    require(e.max_equity_runup == 5 && e.max_equity_drawdown == 0);
}
