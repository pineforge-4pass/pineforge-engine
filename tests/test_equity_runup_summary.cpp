// Derived from rule 25's looks.
#include "equity_runup_fixture.hpp"

int main() {
    using namespace equity_runup;
    Strategy full(Example::HighFirst, false), summary(Example::HighFirst, false);
    require(summary.set_equity_report_mode(ReportMode::SUMMARY_ONLY) == 0);
    full.play();
    summary.play();
    const auto a = full.report();
    const auto b = summary.report(false);
    require(a.max_equity_runup == 8 && b.max_equity_runup == a.max_equity_runup);
    // expectation corrected: fill curve -> 8/1008, because both shorts reach 96 before the stop.
    require(a.max_equity_runup_pct == 8.0 / 1008 * 100);
    require(b.max_equity_runup_pct == a.max_equity_runup_pct);
    require(a.max_equity_drawdown == 10 && b.max_equity_drawdown == a.max_equity_drawdown);
    // expectation corrected: fill curve -> 10/1000, because each short loses 5 at 105.
    require(a.max_equity_drawdown_pct == 1 && b.max_equity_drawdown_pct == 1);
}
