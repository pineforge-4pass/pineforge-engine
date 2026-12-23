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

    // A program's opening pays its own ticket, too: `required > marked_equity
    // - ticket` refuses it (docs/pages/native-engine.md, "Opening admission").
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
        // expectation corrected: acceptance -> placement refusal, because two
        // units need 200 and the second ticket leaves 199 (1.16.0 as well).
        expect_placement_refusal(book, no::Request{buy, "add", ""});
        CHECK(book.native_marked_equity(100) == 200);
        CHECK(book.physical_position().signed_units == 1);
    };
    run(host, setup, {100});
    completed(host);
    // expectation corrected: 2 -> 1 notifications, because the addition is refused.
    CHECK(host.notified.size() == 1);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.back().opened_units == 1);
    CHECK(fills.back().current_ticket == 1);
    CHECK(host.native_working_requests().empty());
    CHECK(host.physical_position().signed_units == 1);
    CHECK(host.native_marked_equity(100) == 200);
}

void an_event_tells_the_fee_that_the_account_has_paid() {
    // At 2.000000025 a unit 0.7 units cost 1.4000000175, half way between two sums of ten
    // digits. The book holds 70,000,000 units of 0.00000001, as a double one last bit
    // more than 0.7, and that bit decides: 1.400000018, where 0.7 gives 1.400000017.
    // "An order pays for the units it trades" (docs/pages/native-engine.md), and one fee
    // is in the event, on the lot and in the money. Nothing is won at the entry's price.
    for (const double side : {1., -1.}) {
        for (const bool at_once : {true, false}) {
            Host host;
            auto setup = spec("one-fee", 2.000000025);
            setup.fee_kind = NativeFeeKind::CashPerUnit;
            setup.ten_digit_money = true;
            setup.initial_capital = 2;
            setup.quantity_grid = .1;
            host.calculation = [&](Host& book) {
                if (book.calculations != 1) return;
                const auto order = put(book, tx(side * .7));
                if (at_once) apply(book, order);
            };
            run(host, setup, {10, 10});
            completed(host);
            const auto fills = events<no::ExecutionAppliedEvent>(host);
            REQUIRE(fills.size() == 1 && host.lots().size() == 1);
            CHECK(host.lots()[0].entry_commission_account == fills[0].current_ticket);
            CHECK(host.native_marked_equity(10) == 2 - fills[0].current_ticket);
        }
    }
}

void addition_uses_the_funds_at_its_fill() {
    // Rule 20: one unit leaves 50 at a script's call. The next open would cost 55.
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
    // expectation corrected: 1 -> 2 units, because a program's opening is asked
    // at its fill, with the gain up to there (docs/pages/native-engine.md, and
    // 1.16.0): 2 * 110 / 2 = 110 fits 100 + 10.
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    CHECK(host.native_working_requests().empty());
    CHECK(host.physical_position().signed_units == 2);
}

void an_opening_is_asked_with_the_equity_a_program_reads() {
    // `required > marked_equity - ticket` refuses a fill (docs/pages/native-engine.md,
    // "Opening admission"). From 0.3 to 0.7 one unit gains 0.4, so 0.45 are there, and
    // nine units need 9 * 0.5 * 0.1 = 0.45. As doubles 0.7 and 0.3 are one last bit
    // less than 0.4 apart, and that is what the unit has gained.
    // expectation corrected: .45 -> one last bit less, and nine units filled -> refused,
    // because native_marked_equity() is the realized balance and what each open lot has
    // won at its own price (native_host.hpp), as in 1.16.0.
    Host host;
    auto setup = spec("equity-read");
    setup.initial_capital = .05;
    setup.price_tick = .1;
    setup.initial_margin_fraction = .1;
    host.calculation = [](Host& book) {
        const double units[] = {1, -1, 9};
        const auto order = put(book, tx(units[book.calculations - 1]));
        if (book.calculations < 3) {
            apply(book, order);
            return;
        }
        CHECK(book.native_marked_equity(.5) == .05 + (.7 - .3));
        const auto result = book.execute_current(command(order));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        CHECK(std::get<no::MatchRejectedEvent>(result).reason == no::MatchRejectReason::InitialMargin);
    };
    run(host, setup, {.3, .7, .5});
    completed(host);
    CHECK(host.physical_position().signed_units == 0);
}

void each_lot_counts_for_itself() {
    // Three lots bought at 0.1 have won nothing there, so 0.125 are left, and four units
    // need 4 * 0.1 * 0.3125 = 0.125. As doubles the average of three times 0.1 is one last
    // bit more than 0.1, and with it the fourth unit would find too little.
    Host host;
    auto setup = spec("lot-by-lot");
    setup.initial_capital = .125;
    setup.price_tick = .1;
    setup.initial_margin_fraction = .3125;
    host.calculation = [](Host& book) {
        for (int lot = 0; lot < 4; ++lot) {
            CHECK(book.native_marked_equity(.1) == .125);
            apply(book, put(book, tx(1)));
        }
    };
    run(host, setup, {.1});
    completed(host);
    CHECK(host.physical_position().signed_units == 4);
}

void a_close_case_is_left_to_the_sum() {
    // Up to twelve lots of one unit bought on tenths, 0.01 a unit in fees, and a capital
    // that is what one more unit needs at 0.3, moved by up to eight last bits. The bound
    // on the equity is wider than that, so each answer has to be that of the equity.
    // expectation corrected: the need in ten digits -> with all its digits, because an account
    // that adds its lots one by one rounds nothing (docs/pages/native-engine.md, "How the
    // account reckons").
    constexpr auto plain = pineforge::order_action::Arithmetic::Plain;
    int paid = 0, refused = 0;
    for (int lots = 1; lots <= 12; ++lots) {
        Account::State state;
        for (int i = 0; i < lots; ++i)
            state.lots.push_back({static_cast<pineforge::order_machine::Ticket>(i + 1), 1, (1 + i % 7) / 10.0,
                                  pineforge::order_action::commission_basis(.01, 1, plain)});
        const auto with = [](double capital) {
            Terms terms{capital, 1, .5, .5, Terms::PerUnit, .01};
            terms.arithmetic = plain;
            return terms;
        };
        Account won({{1, plain}, 0}, with(0));
        won.restore(state);
        const double need = (lots + 1) * .3 * .5;
        double capital = need + .01 - won.equity(.3);
        for (int bit = 0; bit < 8; ++bit) capital = std::nextafter(capital, 0);
        for (int bit = 0; bit < 17; ++bit, capital = std::nextafter(capital, 100)) {
            Account account({{1, plain}, 0}, with(capital));
            account.restore(state);
            const bool fits = need <= account.equity(.3) - .01;
            CHECK(account.affords(Side::Buy, .3, 1) == fits);
            ++(fits ? paid : refused);
        }
    }
    CHECK(paid > 0 && refused > 0);
}

void only_an_opening_needs_the_money() {
    // The position an order leaves has to fit the equity less the fee of the order.
    const auto affords = [](const Account& account, Side side, pineforge::order_machine::Steps units) {
        return account.affords(side, 100, units);
    };
    Account account({1, 1}, {201, 1, 1, 1, Terms::PerOrder, 1});
    CHECK(affords(account, Side::Buy, 2)); // 200 fit 201 - 1
    CHECK(!affords(account, Side::Buy, 3));
    account.booked({1, 1, 100, true, 0, 1, {}}, 0); // its fee leaves 200
    CHECK(!affords(account, Side::Buy, 1)); // two units: 200 > 200 - 1
    CHECK(affords(account, Side::Sell, 2)); // one unit is left on the other side: 100
    CHECK(!affords(account, Side::Sell, 3)); // two are: 200 > 199
    // A close opens nothing, and a side without a margin costs nothing.
    CHECK(affords(account, Side::Sell, 1));
    CHECK(affords(Account({1, 1}, {201, 1, 1, 0}), Side::Sell, 50));

    // At full margin and a point value of two, the first two rungs fit:
    // 100 * 2 <= 500 - 1 and 2 * 99 * 2 <= 500 - 2 tickets - 2 lost.
    // At 98 the two lots have lost 2 + 1 points and a third ticket costs one.
    // Point value one: 3 * 98 = 294 <= 500 - 3 - 3 = 494.
    // Point value two: 3 * 98 * 2 = 588 > 500 - 3 - 6 = 491.
    const double prices[] = {100, 99, 98};
    for (const double point : {1., 2.}) {
        Host host;
        auto setup = spec("ladder", 1);
        setup.initial_capital = 500;
        setup.initial_margin_fraction = 1;
        setup.point_value = point;
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            for (const double price : prices) {
                auto order = tx(1);
                order.trigger = no::Limit{price};
                put(h, order);
            }
        };
        run(host, setup, {101, 100, 99, 98});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(fills.size() == (point == 1 ? 3u : 2u));
        for (std::size_t i = 0; i < fills.size(); ++i) {
            CHECK(fills[i].opened_units == 1 && fills[i].resolved_price == prices[i]);
            CHECK(fills[i].current_ticket == 1);
        }
        REQUIRE(refused.size() == (point == 1 ? 0u : 1u));
        if (point == 2) {
            CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
            CHECK(std::get<no::Limit>(refused.front().request().trigger).price == 98);
        }
        CHECK(host.physical_position().signed_units == (point == 1 ? 3 : 2));
        CHECK(host.native_working_requests().empty());
    }
}

} // namespace

int main() {
    test("initial margin counts only paid fees", margin_uses_only_fees_already_paid);
    test("an event tells the fee that the account has paid",
         an_event_tells_the_fee_that_the_account_has_paid);
    test("an addition uses the funds at its fill", addition_uses_the_funds_at_its_fill);
    test("an opening is asked with the equity a program reads",
         an_opening_is_asked_with_the_equity_a_program_reads);
    test("each lot counts for itself", each_lot_counts_for_itself);
    test("a close case is left to the sum", a_close_case_is_left_to_the_sum);
    test("only an opening needs the money", only_an_opening_needs_the_money);
    return failures == 0 ? 0 : 1;
}
