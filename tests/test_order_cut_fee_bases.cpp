#include <pineforge/order_money.hpp>

#include <iomanip>
#include <iostream>

namespace {
using namespace pineforge::order_machine;
using pineforge::order_action::Arithmetic;

// Three units open for a fee of 20, and two of them close for another 20.
bool cut(Arithmetic how) {
    Terms terms{100, 1, 1, 1, Terms::PerOrder, 20};
    terms.arithmetic = how;
    const bool lot_by_lot = how == Arithmetic::Plain;
    const char* where = lot_by_lot ? "fees on the lots" : "fees in the losses";
    Account account({{0.25, how}, 1}, terms);
    double before = 0;
    Account::Balance opened{};
    const auto observe = [&](double equity) { before = equity; };
    account.booked({1, 12, 10, true, 1, 12, {}}, 0, observe,
                   [&](Account::Balance balance) { opened = balance; });
    if (before != 100 || opened.settled - opened.outstanding != 80 || account.signed_units() != 3) {
        std::cerr << "NOT COMPARED, " << where << ": opening " << before << ','
                  << opened.settled - opened.outstanding << ',' << account.signed_units()
                  << " expected=100,80,3\n";
        return false;
    }
    account.look(10, 0);
    account.booked({1, 8, 10, false, 2, 8, {}}, 0, observe);
    const auto rows = account.closed();
    if (rows.size() != 1) {
        std::cerr << "NOT COMPARED, " << where << ": cuts=" << rows.size() << " expected=1\n";
        return false;
    }
    // Two units take two thirds of the opening and the entire exit.
    // "A partial close and the surviving units each take a share of that opening fee. With
    // `NativeRunSpec::ten_digit_money`, and in every Pine strategy, each share is rounded to ten
    // significant digits" (docs/pages/metrics.md): 20 * 2 / 3 for the trade and 20 / 3 for the
    // unit that stays.
    // An account that charges each lot releases the difference, while excursions price one unit.
    // The cut tells both: the trade's profit, and what the balance has got.
    // expectation corrected with the fees on the lots: 13.33333333 -> 20 * (2 / 3) and
    // 6.666666667 -> 20 * (1 / 3), because an account that charges each lot rounds nothing
    // (docs/pages/native-engine.md, "How the account reckons").
    const double share = lot_by_lot ? 20 * (2 / 3.) : 13.33333333;
    constexpr double left = 20 * (1 / 3.);
    // expectation corrected with the fees in the losses: outstanding 6.666666667 -> 0, settled
    // 66.666666667 -> 60, booked -33.333333333 -> -33.33333333 and open fees 6.666666667 ->
    // 6.66666667, because the losses hold these fees there, and the trade takes its own
    // share out of them (docs/order-machine.md, Equity).
    const double released = lot_by_lot ? 20 - left : share;
    const double held = lot_by_lot ? left : 20 - share;
    const double look = lot_by_lot ? (100 - left) - released : 80;
    const double outstanding = lot_by_lot ? left : 0;
    const double settled = 100 - (lot_by_lot ? released + 20 : (share + 20) + held);
    const auto& row = rows.front();
    const auto balance = account.balance(10);
    if (row.entry_fee == share && row.exit_fee == 20 && row.profit == -share - 20
        && row.drawdown == -share && before == look
        && balance.outstanding == outstanding && balance.settled == settled
        && row.booked == -released - 20 && row.open_fees == held) return true;
    std::cerr << std::setprecision(17) << "FAIL, " << where << ": fees, result, drawdown "
              << row.entry_fee << ',' << row.exit_fee << ',' << row.profit << ',' << row.drawdown
              << " expected=" << share << ",20," << -share - 20 << ',' << -share
              << "; look, outstanding, settled " << before << ',' << balance.outstanding
              << ',' << balance.settled << " expected=" << look << ',' << outstanding << ',' << settled
              << "; booked, open fees " << row.booked << ',' << row.open_fees
              << " expected=" << -released - 20 << ',' << held << '\n';
    return false;
}
} // namespace

int main() {
    const bool lots = cut(Arithmetic::Plain);
    return cut(Arithmetic::TenDigits) && lots ? 0 : 1;
}
