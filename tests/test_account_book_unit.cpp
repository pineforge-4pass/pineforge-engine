#include <pineforge/order_money.hpp>

#include <iomanip>
#include <iostream>

using namespace pineforge::order_machine;

namespace {
// Recorded on TradingView for very large positions: the money takes the count times the step on
// whole 0.00000001 units, and each result on the way is a double. The size here is our own. A
// plain account reads the decimal of the count.
bool large_position() {
    using pineforge::order_action::Arithmetic;
    bool good = true;
    for (const auto how : {Arithmetic::TenDigits, Arithmetic::Plain}) {
        Terms terms{0, 1, 0, 0};
        terms.arithmetic = how;
        Account account({{1, how}, 1}, terms);
        account.booked({1, 24'000'000'003, 1, true, 0, 24'000'000'003, {}}, 0);
        const bool plain = how == Arithmetic::Plain;
        const double units = plain ? 24'000'000'003 : 24'000'000'002.999996;
        if (account.signed_units() == units && account.equity(2) == units) continue;
        std::cerr << "FAIL large position, " << (plain ? "plain" : "ten digits") << std::setprecision(17)
                  << ": expected " << units << " units and equity, got " << account.signed_units()
                  << " and " << account.equity(2) << '\n';
        good = false;
    }
    return good;
}
} // namespace

int main() {
    Market market{1.5e-8, 1};
    const Terms terms{0, 1, 0, 0};
    Account first(market, terms);
    market.step = 0.25;

    // Round the three steps together on the account's own grid.
    // expectation corrected: 5e-8 -> 4e-8, because the money takes "each result on the way as a
    // double" (docs/order-machine.md), and so three steps make 4.4999999999999991 of 1e-8.
    first.booked({1, 3, 1, true, 0, 3, {}}, 0);
    const auto saved = first.state();
    if (first.signed_units() != 4e-8 || first.equity(2) != 4e-8) {
        std::cerr << "FAIL original grid: expected 4e-8 units and equity, got "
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
    return large_position() ? 0 : 1;
}
