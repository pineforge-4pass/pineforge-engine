#include <pineforge/order_money.hpp>

#include <iomanip>
#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    Account account({0.25, 1}, {100, 1, 1, 1, Terms::PerOrder, 20});
    double before = 0, charged = 0;
    const auto observe = [&](double equity) { before = equity; };
    account.booked({1, 12, 10, true, 1, 12, {}}, 0, observe,
                   [&](Account::Balance balance) { charged = balance.outstanding; });
    if (before != 100 || charged != 20 || account.signed_units() != 3) {
        std::cerr << "NOT COMPARED: opening " << before << ',' << charged << ','
                  << account.signed_units() << " expected=100,20,3\n";
        return 1;
    }
    account.look(10, 0);
    account.booked({1, 8, 10, false, 2, 8, {}}, 0, observe);
    const auto rows = account.closed();
    if (rows.size() != 1) {
        std::cerr << "NOT COMPARED: cuts=" << rows.size() << " expected=1\n";
        return 1;
    }
    // Two units take two thirds of the opening and the entire exit.
    // The account releases the difference, while excursions price one unit.
    constexpr double share = 13.33333333, left = 6.666666667;
    constexpr double released = 20 - left;
    const auto& row = rows.front();
    const auto balance = account.balance(10);
    if (row.entry_fee != share || row.exit_fee != 20 || row.profit != -share - 20
        || row.drawdown != -share || before != (100 - left) - released
        || balance.outstanding != left || balance.settled != 100 - (released + 20)) {
        std::cerr << std::setprecision(17) << "FAIL: fees, result, drawdown " << row.entry_fee
                  << ',' << row.exit_fee << ',' << row.profit << ',' << row.drawdown
                  << " expected=" << share << ",20," << -share - 20 << ',' << -share
                  << "; look, outstanding, settled " << before << ',' << balance.outstanding
                  << ',' << balance.settled << " expected=" << (100 - left) - released
                  << ',' << left << ',' << 100 - (released + 20) << '\n';
        return 1;
    }
}
