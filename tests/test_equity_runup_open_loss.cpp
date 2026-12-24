// Derived from rule 25's looks.
#include "equity_runup_fixture.hpp"

int main() {
    equity_runup::both_sides(equity_runup::Example::Recovery, 0);
    // One lot is closed 5 behind while the other one is 5 ahead: the low stays 1000. Then a third
    // one opens against an open loss of 5. Without a fee the closed money, 995, is no new low there,
    // and all of them end at 1014 (recorded).
    equity_runup::both_extremes(equity_runup::Example::AddedToLoss, 14, 10);
    // A fee of 1 an order moves the closed money, here to 991, and that is one (recorded). The best
    // look is at the end, behind the first of the two lots that share the last fee: 997.5 and 12 open.
    equity_runup::both_extremes(equity_runup::Example::ChargedAddedToLoss, 18.5, 14, 991);
}
