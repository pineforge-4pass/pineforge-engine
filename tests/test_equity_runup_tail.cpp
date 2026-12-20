// Derived from rule 25's looks.
#include "equity_runup_fixture.hpp"

int main() {
    using namespace equity_runup;
    for (bool summary : {false, true}) {
        Strategy strategy(Example::StopFirst, true);
        if (summary) require(strategy.set_equity_report_mode(ReportMode::SUMMARY_ONLY) == 0);
        strategy.play();
        const auto once = strategy.report(!summary);
        const double original = strategy.replace_tail(1015);
        require(strategy.drawdown() == 10);
        const auto edited = strategy.report(!summary);
        require(edited.max_equity_runup == 10 && edited.max_equity_drawdown == 10);
        strategy.replace_tail(original);
        const auto twice = strategy.report(!summary);
        require(once.max_equity_runup == 10);
        require(twice.max_equity_runup == once.max_equity_runup);
        require(twice.max_equity_runup_pct == once.max_equity_runup_pct);
        require(twice.max_equity_drawdown == once.max_equity_drawdown);
        // expectation corrected: fill curve -> 1%, because two units fall 5 from a peak of 1000.
        require(once.max_equity_drawdown == 10 && once.max_equity_drawdown_pct == 1);
        require(twice.max_equity_drawdown_pct == once.max_equity_drawdown_pct);
    }
}
