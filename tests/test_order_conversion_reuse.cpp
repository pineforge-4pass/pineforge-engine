// SPDX-License-Identifier: Apache-2.0
#include <pineforge/order_action.hpp>

#include <cfenv>
#include <cstring>

int main() {
    using namespace pineforge::order_action;
    // A size can recur after another order has used a different grid.
    const SizeDecimal first(0.125);
    const SizeDecimal other(0.25);
    if (first.digits != 125 || first.power != -3 || other.digits != 25 || other.power != -2)
        return 1;
    int misses = 0;
    const auto decimal = money_detail::sizes.get({0.125}, [&] {
        ++misses;
        return SizeDecimal{0, 0};
    });
    if (misses || decimal.digits != first.digits || decimal.power != first.power) return 1;

    // The same amount can be priced at several precisions and with either sign.
    const double amount = 1.235;
    const double coarse = rounded_money(amount, 3);
    const double fine = rounded_money(amount, 15);
    const double debit = rounded_money(-amount, 3);
    if (coarse != 1.24 || fine != amount || debit != -1.24) return 1;
    // Up to fourteen digits an amount is cut where it stands and keeps
    // nothing. Only the longer cut is kept for the next time.
    const auto asked = [&](double digits) {
        return money_detail::amounts.get({amount, digits, double(std::fegetround())}, [&] {
            ++misses;
            return 0.0;
        });
    };
    const auto again = asked(15);
    if (misses || std::memcmp(&again, &fine, sizeof fine)) return 1;
    asked(3);
    if (misses != 1) return 1;
    for (int i = 2; i < 12; ++i) rounded_money(i * amount, 15);
    const auto after = rounded_money(amount, 15);
    if (std::memcmp(&after, &fine, sizeof fine) || !std::signbit(rounded_money(-0.0))) return 1;
}
