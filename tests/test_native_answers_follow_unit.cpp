// SPDX-License-Identifier: Apache-2.0
// An order without room in the unit of a native book makes that unit larger
// (tests/test_native_growing_unit.cpp). What the run has kept as a count of the old unit
// is no answer in the new one: the fee of the last fill, and the units that a turn closes.
// Every number here is worked out by hand.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

NativeRunSpec million(double percent = 0) {
    auto out = spec("answers-follow-unit", percent);
    out.initial_capital = 1000000;
    out.price_tick = 1e-7;
    out.fee_kind = NativeFeeKind::Percent;
    out.close_execution = NativeCloseExecution::NextEligiblePoint;
    return out;
}

// The book counts in 0.00000001 before this order and in 0.0000001 from its call on.
void put_larger(Host& h, const no::Request& order) {
    const auto* book = NativeExecutionConsumer::settlement_book(h);
    REQUIRE(book && book->book_unit() == 1e-8);
    put(h, order);
    REQUIRE(book->book_unit() == 1e-7);
}

// 1e10 units are 1e18 counts of the first unit, and 1e11 units are as many of the second. Both
// orders trade at 0.000004 and cost 0.1 %: of 40,000 and of 400,000.
void fee_of_as_many_counts() {
    test("ten times the units pay ten times the fee", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, tx(1e10));
            if (h.calculations == 2) put_larger(h, tx(1e11));
        };
        run(host, million(0.1), {4e-6, 4e-6, 4e-6});
        completed(host);
        REQUIRE(host.lots().size() == 2);
        near(host.lots()[0].entry_commission_account, 40);
        near(host.lots()[1].entry_commission_account, 400);
        near(host.native_marked_equity(4e-6), 999560);
    });
}

// The call of a turn adds the units that it closes to its own: 9e10 and 9e10. They are 9e17 and
// 9e17 counts of the second unit. The 9e18 of the first one would leave no room there either.
void units_that_a_turn_closes() {
    test("a turn counts what it closes in the new unit", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) put(h, tx(9e10));
            if (h.calculations == 2) put_larger(h, {no::ReverseTo{-9e10}, "turn", ""});
        };
        run(host, million(), {4e-6, 4e-6, 5e-6});
        completed(host);
        CHECK(host.physical_position().signed_units == -9e10);
        near(host.net(), 90000);
    });
}
} // namespace

int main() {
    fee_of_as_many_counts();
    units_that_a_turn_closes();
    return failures ? 1 : 0;
}
