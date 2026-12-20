// Derived from rule 1's order of the extremes and rule 25's looks.
#include "equity_runup_fixture.hpp"

int main() {
    using namespace equity_runup;
    both_sides(Example::StopFirst, 10, 995);
    both_sides(Example::HighFirst, 8);
}
