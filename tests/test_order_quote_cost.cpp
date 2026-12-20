#include <pineforge/order_money.hpp>

#include <cmath>
#include <iostream>

int main() {
    using namespace pineforge::order_machine;
    Account account({0.25, 1}, {60, 1, 0.25, 1, Terms::Percent, 0, true, 0, 0});
    account.booked({1, -8, 120, true, 1, 8, {}}, 0);
    // A previous call has already projected the cover. The four steps
    // left short cost 120, not the incoming four steps' 30. The limit
    // itself would fit under the remaining short's price ceiling of 60.
    const auto partial = account.asked({true, Side::Buy, 4, 4, {Price::Limit, 55}, -8, 120});
    if (!partial.refused || partial.units) {
        std::cerr << "FAIL: partial cover refused=" << partial.refused << " units=" << partial.units
                  << " expected=1,0\n";
        return 1;
    }
    const Asked turn{true, Side::Buy, 4, 12, {}, -8, 120};
    account.rate(2);
    const auto exact = account.asked(turn);
    account.rate(4);
    const auto cut = account.asked(turn);
    // At 60 the turn fits exactly. At 120 only the cover remains, with
    // no position to fund and no price ceiling.
    if (exact.refused || exact.units != 12 || exact.highest != 120
        || cut.refused || cut.units != 8 || !std::isinf(cut.highest)) {
        std::cerr << "FAIL: turn " << exact.units << '@' << exact.highest << " cut "
                  << cut.units << '@' << cut.highest << " expected=12@120,8@inf\n";
        return 1;
    }
}
