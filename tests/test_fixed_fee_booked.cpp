// A fee with more digits than the booking keeps. A fee per contract is cut to
// ten digits once, for the whole order. A fixed fee per order counts as it is
// declared; only the share of each lot is cut.
// A fee in percent is cut twice: the fee of one unit, then that of the order.
#include <pineforge/order_action.hpp>

#include <cstdio>

namespace {
namespace order = pineforge::order_action;
using pineforge::CommissionType;
int failures = 0;

void check(const char* name, double got, double want) {
    if (got == want) {
        std::printf("PASS %s %.17g\n", name, got);
        return;
    }
    ++failures;
    std::printf("FAIL %s got %.17g want %.17g\n", name, got, want);
}
} // namespace

int main() {
    const double fee = 1.23456789012345;
    const double booked = order::rounded_money(fee);
    if (booked == fee) {
        std::printf("NOT COMPARED: %.17g keeps no more digits than the booking\n", fee);
        return 1;
    }
    // The same declared amount per contract, on one unit, is booked.
    check("per contract, one unit",
          order::fill_commission(CommissionType::CASH_PER_CONTRACT, fee, 100.0, 1.0, 1.0, 1.0), booked);
    // Per order: the amount as it is declared, whatever the order's size. Derived from the
    // rule for fees, not recorded.
    // expectation corrected: 1.23456789 -> 1.23456789012345, because a fixed fee is no longer
    // cut before the lots share it.
    check("per order, three units",
          order::fill_commission(CommissionType::CASH_PER_ORDER, fee, 100.0, 1.0, 1.0, 3.0), fee);
    // Derived as well. Of 1.00000000049 for 3 units one unit pays 0.33333333349..., cut to
    // 0.3333333335, and two units pay 0.66666666699..., cut to 0.666666667. A fee cut before it
    // is shared would be 1, and the shares 0.3333333333 and 0.6666666667.
    const auto shared = order::commission_basis(
        order::fill_commission(CommissionType::CASH_PER_ORDER, 1.00000000049, 100.0, 1.0, 1.0, 3.0), 3.0);
    check("per order, one unit of three", order::commission_share(shared, 1.0), 0.3333333335);
    check("per order, two units of three", order::commission_share(shared, 2.0), 0.666666667);
    // A fee the booking already keeps is unchanged.
    check("per order, short fee",
          order::fill_commission(CommissionType::CASH_PER_ORDER, 2.5, 100.0, 1.0, 1.0, 3.0), 2.5);
    // The rule is recorded on TradingView; the numbers here are our own. One unit pays
    // 11111.11 * 0.11111% = 12.345554321, cut to 12.34555432. For 1.7 units that is 20.987442344,
    // cut again to 20.98744234. One cut at the end would give 20.9874423457, so 20.98744235.
    check("in percent, 1.7 units",
          order::fill_commission(CommissionType::PERCENT, 0.11111, 11111.11, 1.0, 1.0, 1.7), 20.98744234);
    return failures == 0 ? 0 : 1;
}
