// Derived from rule 2's pause at a trail's start, rule 12's trails and rule 25's looks.
#include "equity_runup_fixture.hpp"

namespace {
using namespace equity_runup;

struct TrailStart final : source::PineStrategyHost {
    explicit TrailStart(bool buy) : tape{buy, {}} {
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        tape.flat(100);
        tape.flat(100);
        tape.flat(90);
        tape.flat(96);
        tape.flat(90);
        tape.bar(90, 100, 90, 100);
    }

    Tape tape;
    double rise = 0;
    void on_source_bar(const Bar&) override {
        const double missing = std::numeric_limits<double>::quiet_NaN();
        switch (pine_bar_index()) {
        case 0: strategy_entry("first", tape.buy); break;
        case 1: strategy_entry("second", tape.buy); break;
        case 2: strategy_close("first"); break;
        case 4: strategy_exit("trail", "second", missing, missing, 2, 20); break;
        }
        rise = max_runup_;
    }
};
}

int main() {
    for (bool buy : {true, false}) {
        TrailStart host(buy);
        const auto& tape = host.tape;
        host.run(tape.rows.data(), static_cast<int>(tape.rows.size()));
        require(host.last_error().empty() && host.closed_trade_count() == 1);
        require(host.get_trade(0).exit_price == tape.price(96));
        require(host.live_position_size() == (buy ? 1 : -1));
        // At cost the open profit is zero. Only the trail start two ticks
        // later lowers the low to 996 + 2 before equity reaches 1006.
        ReportC report{};
        host.fill_report(&report);
        const auto e = report.metrics.equity;
        BacktestEngine::free_report(&report);
        require(host.rise == 8 && e.max_equity_runup == host.rise);
        // Neither the start nor the high is a fill on this bar (rules :255-256).
        require(e.max_equity_runup_pct == 8.0 / 1006 * 100);
    }
}
