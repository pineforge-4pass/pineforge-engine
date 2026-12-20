// Derived from rule 3a's closing look and rule 25's looks.
#include "equity_runup_fixture.hpp"

namespace {
using namespace equity_runup;

struct CloseRound final : source::PineStrategyHost {
    explicit CloseRound(bool buy) : tape{buy, {}} {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.pyramiding = 2;
        config.slippage = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        tape.flat(95);
        tape.flat(99);
        tape.bar(109, 109, 106, 106);
        tape.flat(100);
    }

    Tape tape;
    double drop = 0;
    void on_source_bar(const Bar&) override {
        const double missing = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("first", tape.buy, missing, tape.price(99));
        if (pine_bar_index() == 1) strategy_entry("second", tape.buy, missing, tape.price(109));
        if (pine_bar_index() == 2) strategy_close("first", {}, missing, missing, true);
        drop = max_drawdown_;
    }
};
}

int main() {
    for (bool buy : {true, false}) {
        CloseRound host(buy);
        const auto& tape = host.tape;
        host.run(tape.rows.data(), static_cast<int>(tape.rows.size()));
        require(host.last_error().empty() && host.closed_trade_count() == 1);
        const auto sale = host.get_trade(0);
        require(sale.entry_price == 100 && sale.exit_price == tape.price(105) && sale.exit_bar_index == 2);
        // The immediate cut leaves 1005 and a loss of 5 at the fill.
        // The loss is only 4 at the close, so the peak rises to 1001.
        ReportC report{};
        host.fill_report(&report);
        const auto e = report.metrics.equity;
        BacktestEngine::free_report(&report);
        require(host.drop == 6 && e.max_equity_drawdown == host.drop);
        // expectation corrected: fill curve -> 6/1001, because 1005 - 10 leaves 995.
        require(e.max_equity_drawdown_pct == 6.0 / 1001 * 100);
    }
}
