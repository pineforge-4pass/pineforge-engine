// Derived from rule 1's walk of each smaller bar and rule 25's looks.
#include "equity_runup_fixture.hpp"

int main() {
    using namespace equity_runup;
    Strategy strategy(Example::StopFirst, true);
    auto& tape = strategy.tape;
    for (int i = 0; i < 9; ++i) tape.flat(100);
    // The first piece reaches 110 with both lots intact. The chart bar
    // alone would put the nearer stop first.
    tape.bar(100, 110, 100, 100);
    tape.bar(100, 100, 95, 100);
    tape.flat(100);
    strategy.run(tape.rows.data(), static_cast<int>(tape.rows.size()), "1", "3", true);
    require(strategy.last_error().empty());
    strategy.check(20);
    strategy.check_drop(10);
}
