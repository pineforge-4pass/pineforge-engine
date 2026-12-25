// Derived from rule 25's looks.
#include "equity_runup_fixture.hpp"

int main() {
    equity_runup::both_extremes(equity_runup::Example::HigherPeak, 10, 8, 1000, 1002);

    // The peak takes the equity in as well where what is open has neither won nor lost (recorded).
    // One lot has won 4 while the other one was 6 behind. The other one comes back to its own
    // price and ends 10 below it: the fall counts from 1004.
    pineforge::metrics::EquityExtremes path;
    double low = 1000, peak = 1000;
    path.settle(1004, -6, low, peak);
    path.halt(1004, 0, low, peak);
    path.settle(994, 0, low, peak);
    equity_runup::require(peak == 1004 && path.drawdown == 10);
    equity_runup::require(path.drawdown_percent() == 10.0 / 1004 * 100);
}
