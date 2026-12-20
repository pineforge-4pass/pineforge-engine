// Derived from rule 22's drawdown limit.
#include "equity_runup_fixture.hpp"

namespace {
using namespace equity_runup;

struct RiskClose final : source::PineStrategyHost {
    RiskClose() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.pyramiding = 2;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            set_pine_risk_max_drawdown(5, false);
            strategy_entry("first", true);
        }
        if (pine_bar_index() == 1) strategy_entry("second", true);
        if (pine_bar_index() == 2) strategy_close("first");
    }
};
}

int main() {
    RiskClose host;
    Tape tape{true, {}};
    tape.flat(100);
    tape.flat(100);
    // The open dip exceeds the limit, but only a cut triggers the risk check.
    tape.bar(100, 101, 90, 100);
    tape.flat(96);
    tape.flat(110);
    host.run(tape.rows.data(), static_cast<int>(tape.rows.size()));
    require(host.last_error().empty() && host.closed_trade_count() == 2);
    const auto exit = host.get_trade(1);
    require(exit.entry_id == "second" && exit.exit_bar_index == 3 && exit.exit_price == 96);
    require(exit.close_cause == execution::CloseCause::RiskLimit);
}
