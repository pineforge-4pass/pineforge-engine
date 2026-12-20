// Derived from rule 1's path through a bar and rule 25's looks.
#include "equity_runup_fixture.hpp"

int main() {
    equity_runup::both_extremes(equity_runup::Example::IntrabarDip, 2, 5);
}
