// A fixed fee per order with more digits than the booking keeps. The fee is
// booked once, as a fee per contract on one unit is: the order's ticket and
// every share of it start from the booked amount, not the declared digits.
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
    // Per order: the same booking, whatever the order's size.
    check("per order, three units",
          order::fill_commission(CommissionType::CASH_PER_ORDER, fee, 100.0, 1.0, 1.0, 3.0), booked);
    // A fee the booking already keeps is unchanged.
    check("per order, short fee",
          order::fill_commission(CommissionType::CASH_PER_ORDER, 2.5, 100.0, 1.0, 1.0, 3.0), 2.5);
    return failures == 0 ? 0 : 1;
}
