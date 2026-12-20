#include <pineforge/order_money.hpp>

#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    Market market{1.5e-8, 1};
    const Terms terms{0, 1, 0, 0};
    Account first(market, terms);
    market.step = 0.25;

    // Round the three steps together on the account's own grid.
    first.booked({1, 3, 1, true, 0, 3, {}}, 0);
    const auto saved = first.state();
    if (first.signed_units() != 5e-8 || first.equity(2) != 5e-8) {
        std::cerr << "FAIL original grid: expected 5e-8 units and equity, got "
                  << first.signed_units() << " and " << first.equity(2) << '\n';
        return 1;
    }

    // Saved lots carry counts. The receiving account supplies the step and rate.
    Account second(market, terms);
    second.restore(saved);
    const double before = second.equity(2);
    second.rate(2);
    if (second.signed_units() != 0.75 || before != 0.75 || second.equity(2) != 1.5) {
        std::cerr << "FAIL restored grid: expected 0.75 units and equity 0.75 then 1.5, got "
                  << second.signed_units() << " and " << before << " then " << second.equity(2) << '\n';
        return 1;
    }
}
