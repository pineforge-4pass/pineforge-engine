// SPDX-License-Identifier: Apache-2.0
// Three units pay one fee of 20,000 and leave one by one. The trade of each shows its share in
// ten digits, 6,666.666667, and three of these are 0.000001 more than the fee. The money pays
// the fee and not the shares: behind each close it is less by the whole fees charged so far.
#include "native_current_fixture.hpp"

#include <pineforge/order_money.hpp>

#include <cmath>

using namespace r4_test;

namespace {

// Derived from rules (machine play); no outside check on these numbers.
constexpr double capital = 150000, fee = 20000, price = 48, share = 6666.666667;

void one_fee_over_three_closes() {
    namespace om = pineforge::order_machine;
    om::Account account({1, 1}, {capital, 1, 1, 1, om::Terms::PerOrder, fee});
    account.booked({1, 3, price, true, 1, 3, {}}, 0);

    Host host;
    auto setup = spec("shared-entry-fee", fee);
    setup.initial_capital = capital;
    setup.ten_digit_money = true;
    host.calculation = [&](Host& book) {
        apply(book, put(book, tx(3)));
        for (int closes = 1; closes <= 3; ++closes) {
            apply(book, put(book, reduce(1)));
            account.booked({1, 1, price, false, static_cast<om::Ticket>(closes + 1), 1, {}}, 0);
            const auto cuts = account.closed();
            REQUIRE(book.rows().size() == static_cast<std::size_t>(closes) && cuts.size() == 1);
            const auto row = book.rows()[closes - 1];
            CHECK(row.entry_commission == share && cuts.front().entry_fee == share);
            CHECK(row.commission == share + fee && row.pnl == -row.commission);
            // One fee for the opening and one for each close.
            const double left = capital - (closes + 1) * fee;
            CHECK(std::abs(book.native_marked_equity(price) - left) < 1e-9);
            CHECK(std::abs(account.equity(price) - left) < 1e-9);
        }
    };
    run(host, setup, {price});
    completed(host);
    CHECK(host.calculations == 1);
}

} // namespace

int main() {
    test("one fee over three closes", one_fee_over_three_closes);
    std::printf("test_shared_entry_fee_balance: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
