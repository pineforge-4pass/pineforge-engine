#include "native_current_fixture.hpp"
#include <pineforge/order_money.hpp>

using namespace r4_test;

namespace {
using pineforge::order_machine::Account;
using pineforge::order_machine::Side;
using pineforge::order_machine::Terms;

void margin_uses_only_fees_already_paid() {
    // Rule 19: the account has paid one ticket and has not paid the next.
    Account account({1, 1}, {201, 1, 1, 1, Terms::PerOrder, 1});
    account.booked({1, 1, 100, true, 0, 1, {}}, 0);
    CHECK(account.equity(100) == 200);
    CHECK(account.asked({false, Side::Buy, 1, 1, {}, 1, 100}).units == 1);
    account.booked({2, 1, 100, true, 0, 1, {}}, 0);
    CHECK(account.equity(100) == 199);
    CHECK(account.asked({false, Side::Sell, 4, 4, {}, 2, 100}).refused);

    // The direct broker inspects the candidate ticket too. Only 199
    // would remain after the second purchase, short of the required 200.
    Host host;
    auto setup = spec("paid-fees", 1);
    setup.initial_capital = 201;
    setup.initial_margin_fraction = 1;
    host.calculation = [](Host& book) {
        apply(book, put(book, tx(1)));
        CHECK(book.native_marked_equity(100) == 200);
        no::Sized buy;
        buy.side = no::Side::Long;
        buy.basis = no::CashValue{100};
        buy.time = no::SizeTime::AtAcceptance;
        const auto result = book.submit(no::Request{buy, "add", ""});
        CHECK(result.reason == no::RequestRejectReason::PlacementAdmission);
        CHECK(book.native_working_requests().empty());
        CHECK(book.physical_position().signed_units == 1);
    };
    run(host, setup, {100});
    completed(host);
    CHECK(host.notified.size() == 1);
}

void addition_uses_call_funds() {
    // Rule 20: one unit leaves 50 at the call. The next open would cost 55.
    Account account({1, 1}, {100, 1, 0.5, 0.5});
    account.booked({1, 1, 100, true, 0, 1, {}}, 0);
    const auto add = account.asked({false, Side::Buy, 1, 1, {}, 1, 100});
    CHECK(add.units == 1 && add.highest == 100);

    Host host;
    auto setup = spec("addition-funds");
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 0.5;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    host.calculation = [](Host& book) {
        if (book.calculations != 1) return;
        apply(book, put(book, tx(1)));
        put(book, tx(1, "add"));
    };
    run(host, setup, {100, 110});
    completed(host);
    // The broker marks its existing unit at 110 before admitting the addition.
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    CHECK(host.physical_position().signed_units == 2);
}

} // namespace

int main() {
    test("initial margin counts only paid fees", margin_uses_only_fees_already_paid);
    test("an addition uses funds at the call", addition_uses_call_funds);
    return failures == 0 ? 0 : 1;
}
