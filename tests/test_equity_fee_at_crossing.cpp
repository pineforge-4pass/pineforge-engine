// Derived from rule 25's crossings between halts and rule 17's commissions.
#include "equity_runup_fixture.hpp"

int main() {
    equity_runup::both_extremes(equity_runup::Example::ChargedCrossing, 4, 2, 999);
}
