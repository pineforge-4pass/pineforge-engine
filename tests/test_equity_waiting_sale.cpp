// Derived from rule 25's looks and rule 17's commissions.
#include "equity_runup_fixture.hpp"

int main() {
    equity_runup::both_extremes(equity_runup::Example::WaitingSale, 4, 1, 999);
}
