// Derived from rule 7's close of every lot and rule 25's lot comparisons.
#include "equity_runup_fixture.hpp"

int main() {
    equity_runup::both_sides(equity_runup::Example::Together, 10);
    // The rule is recorded on TradingView; the prices here are our own. The account looks after
    // each lot, with that lot's own share of the order's fee. One unit and three open at 100, and
    // each order costs 2: the low is 996. All four close at 110. Behind the first lot, with a
    // quarter of the fee, the equity is 996 + 10 - 0.5 + 30 = 1035.5. Behind the second it is 1034.
    equity_runup::both_extremes(equity_runup::Example::SharedFee, 39.5, 4, 996);
}
