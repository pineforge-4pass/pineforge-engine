// SPDX-License-Identifier: Apache-2.0
// A native request has one balance. When its group has taken all of it, the
// request is done and its exit leaves the lot in the same step. In the machine
// an exit cut to zero stays on its lot, and the next look gives it units again.
#include "../src/native_execution_consumer.hpp"
#include "cancel_by_number.hpp"
#include "native_current_fixture.hpp"

#include <utility>

namespace {
using namespace r4_test;
namespace om = pineforge::order_machine;

// Ten units from 100. "first" sells five at 105, and their group takes the five
// of "second". One more unit is sold at 106. That sale brings a look at the lot,
// and the exit still there gets what is left: 10 - 5 - 1 = 4.
// An exit taken off the lot after the cut gets nothing.
void the_machine_alone(bool taken_off) {
    om::Machine book({1, 1});
    book.start_calculation(100);
    book.place(book.quote({"lot", "lot"}, om::Side::Buy, 10, {}));
    REQUIRE(book.jump(100).size() == 1 && book.held() == 10);

    book.start();
    const auto offer = [&](const char* key, double limit, std::uint64_t call) {
        om::Cover exit{{key, key, om::From::NextPoint, {om::Group::Reduce, "7"}}, {"lot"},
                       QuantityIntent::units(5), {{om::Price::Limit, limit}}};
        exit.terms.call = call;
        book.protect(std::move(exit));
    };
    offer("first", 105, 1);
    offer("second", 110, 2);
    REQUIRE(book.jump(105).size() == 1 && book.held() == 5 && book.exit_count() == 1);
    const auto cut = book.lots().front().exits.front();
    REQUIRE(cut.terms.key == "second" && cut.work.at(0).steps == 0);
    if (taken_off) cancel_by_number(book, {cut.cover, cut.number});

    book.start();
    book.place(book.quote({"later", "later"}, om::Side::Sell, 1, {}));
    REQUIRE(book.jump(106).size() == 1 && book.held() == 4);
    CHECK(book.exit_count() == (taken_off ? 0u : 1u));
    const auto last = book.jump(110);
    REQUIRE(last.size() == (taken_off ? 0u : 1u));
    if (!taken_off) CHECK(last[0].terms.key == "second" && last[0].steps == 4);
    CHECK(book.held() == (taken_off ? 4 : 0));
}

struct Case {
    const char* name;
    no::Request second;
    bool one_lot; // bound to the first lot, or else a close of the whole position
    bool known;   // its size is known before its own turn
};

no::Request priced(no::Request request, no::Trigger trigger) {
    request.trigger = trigger;
    return request;
}

// Two lots of ten from 100. "first" sells five at 105, and the group takes as
// much from "second". One more unit is sold at 106. The price then reaches the
// limit at 110, and at 100 the stop of a trail that has followed it from 103.
// Neither trades: 20 - 5 - 1 = 14 units stay.
void a_native_request(const Case& c) {
    Host host;
    no::RequestHandle lot, first, second;
    const auto off_the_lot = [&](Host& h) {
        CHECK(!h.native_working_request(second));
        const auto* book = NativeExecutionConsumer::settlement_book(h);
        REQUIRE(book);
        CHECK(!book->holds(second.incarnation));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            lot = put(h, tx(10, "lot"));
            put(h, tx(10, "next lot"));
        } else if (h.calculations == 2) {
            auto sale = priced(reduce(5, "first"), no::Limit{105});
            sale.group = no::Member{7, 1, no::GroupEffect::Reduce};
            first = put(h, sale);
            auto exit = c.second;
            if (c.one_lot) exit.owner = no::BindOpening{lot, h.cycle()};
            exit.group = no::Member{7, 2, no::GroupEffect::Reduce};
            second = put(h, exit);
        } else if (h.calculations == 3) {
            // A limit and a trail are one order in the queue for all the lots in their scope.
            const auto* book = NativeExecutionConsumer::settlement_book(h);
            REQUIRE(book && book->holds(second.incarnation));
        } else if (h.calculations == 4) {
            put(h, reduce(1, "later"));
        } else if (c.known || h.calculations == 7) {
            off_the_lot(h);
        }
    };
    // A program's first look at the book after the cut.
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (c.known && fill.handle() == first) off_the_lot(h);
    };
    auto setup = spec("group-takes-all");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 103, 105, 106, 110, 100});
    completed(host);
    CHECK(host.calculations == 7);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4);
    CHECK(fills[2].handle() == first);
    near(fills[2].closed_units, 5);
    near(fills[2].resolved_price, 105);
    CHECK(fills[3].request().label == "later");
    near(fills[3].closed_units, 1);
    near(host.physical_position().signed_units, 14);

    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1 && gone[0].cause);
    CHECK(gone[0].handle() == second && gone[0].reason == no::CancelReason::Group);
    if (c.known) {
        const auto cuts = events<no::ReservationReducedEvent>(host);
        REQUIRE(cuts.size() == 1);
        CHECK(cuts[0].recipient == second);
        near(cuts[0].before.q, 5);
        near(cuts[0].actual_deduction, 5);
        CHECK(gone[0].cause->ordinal == fills[2].ordinal);
    } else {
        // At its turn four units are left in its lot. Half of them is two,
        // and the group has five to take.
        const auto sizes = events<no::TermsResolvedEvent>(host);
        REQUIRE(sizes.size() == 1);
        CHECK(sizes[0].handle() == second);
        near(sizes[0].pending_total, 5);
        near(sizes[0].effective_deduction, 2);
        CHECK(gone[0].cause->ordinal == sizes[0].ordinal);
    }
}

} // namespace

int main() {
    test("machine alone, left on its lot", [] { the_machine_alone(false); });
    test("machine alone, taken off its lot", [] { the_machine_alone(true); });
    const no::Request half{no::Reduce{no::ScopeFraction{0.5}}, "second", ""};
    const Case cases[] = {
        {"limit on one lot", priced(reduce(5, "second"), no::Limit{110}), true, true},
        {"trail on both lots", priced(reduce(5, "second"), no::Trail{2, 103}), false, true},
        {"trail for half of one lot", priced(half, no::Trail{2, 103}), true, false},
    };
    for (const auto& c : cases) test(c.name, [&] { a_native_request(c); });
    std::printf("test_native_group_takes_all: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
