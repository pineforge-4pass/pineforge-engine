// Derived from rule 25's lots at the booked price and looks at the path price.
#include "equity_runup_fixture.hpp"

int main() {
    equity_runup::both_extremes(equity_runup::Example::Slipped, 2, 1);
}
