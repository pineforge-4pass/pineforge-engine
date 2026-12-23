// SPDX-License-Identifier: Apache-2.0
// An order is over when its units have traded. A trail for one unit that has sold one
// is gone, whatever else stands in the book, and the rest of its lot stays.
//
// One lot of two units, a trail for one of them two points behind the best price, and
// another close at 1000, where no price comes. A program first, then the machine alone.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

using namespace r4_test;
namespace om = pineforge::order_machine;

namespace {

// What the machine still holds of a program: so many orders.
void check_left(const Host& host, std::size_t orders) {
    const auto* book = NativeExecutionConsumer::settlement_book(host);
    REQUIRE(book);
    CHECK(book->state().orders.size() == orders);
}

// The trail counts from 110, the first price after its call, so its stop is 108 and it
// sells at 107. One that began again there would sell the other unit at 104.
void a_program_keeps_one() {
    Host h;
    no::RequestHandle trail;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(2));
        if (host.calculations == 4) check_left(host, 1); // the far close
        if (host.calculations != 2) return;
        auto close = reduce(1, "trail");
        close.trigger = no::Trail{2};
        trail = put(host, close);
        auto far = reduce(1, "far");
        far.trigger = no::Limit{1000};
        put(host, far);
    };
    run(h, spec("one-unit-stays"), {100, 100, 110, 107, 104, 101});
    completed(h);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == trail && fills[1].terminal);
    near(fills[1].closed_units, 1);
    near(fills[1].resolved_price, 107);
    near(h.physical_position().signed_units, 1);
}

// The host names so many units for a close that asks for them, once.
struct Named final : Host {
    explicit Named(double units) : units(units) {}
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)
            && !std::holds_alternative<no::RemainingUnits>(facts.remaining)) terms.units = units;
        return terms;
    }
    const double units;
};
const no::Request asks_for_units{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""};

// A close whose host names no units ends without effect, as in version 1.16.0: at the
// turn of a trail, or at once. The two units stay, and the machine holds nothing of it.
void no_units_named(bool at_once) {
    Named h(0);
    no::RequestHandle order;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(2));
        if (host.calculations == 2) {
            auto close = asks_for_units;
            if (!at_once) close.trigger = no::Trail{2};
            order = put(host, close);
            if (at_once) {
                CHECK(std::holds_alternative<no::NoEffectEvent>(host.execute_current(command(order))));
                check_left(host, 0);
            }
        }
        if (host.calculations == 4) check_left(host, 0);
    };
    run(h, spec("no-units-named"), {100, 100, 110, 107, 104});
    completed(h);
    const auto none = events<no::NoEffectEvent>(h);
    REQUIRE(none.size() == 1);
    CHECK(none[0].handle() == order);
    CHECK(events<no::ExecutionAppliedEvent>(h).size() == 1);
    near(h.physical_position().signed_units, 2);
}

// "A close on a roster stands until it has traded its units" (docs/pages/native-engine.md,
// "Cohorts"). A trail for three on a roster that holds a lot of two, and a lot beside the
// roster. The trail sells two at 107, and 3 - 2 = 1 waits as one order. Nothing of it stays
// on the lot beside the roster. The next lot of the roster is bought at 107, and one of its
// two units is sold there.
void the_rest_is_one_order() {
    Named h(3);
    no::CohortHandle roster{};
    no::RequestHandle trail;
    h.calculation = [&](Host& host) {
        const auto join = [&] { host.cohort_add(roster, put(host, tx(2))); };
        if (host.calculations == 1) {
            roster = host.cohort_open();
            join();
            put(host, tx(2, "beside"));
        } else if (host.calculations == 2) {
            auto close = asks_for_units;
            close.trigger = no::Trail{2};
            close.owner = no::BindCohort{roster};
            trail = put(host, close);
        } else if (host.calculations == 4) {
            check_left(host, 1);
            join();
        } else if (host.calculations == 5) {
            check_left(host, 0);
        }
    };
    run(h, spec("the-rest-is-one-order"), {100, 100, 110, 107, 107});
    completed(h);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 5);
    CHECK(fills[2].handle() == trail && !fills[2].terminal);
    near(fills[2].closed_units, 2);
    near(fills[2].resolved_price, 107);
    CHECK(fills[4].handle() == trail && fills[4].terminal);
    near(fills[4].closed_units, 1);
    near(fills[4].resolved_price, 107);
    near(h.physical_position().signed_units, 3);
}

// Whole units and whole prices. Each order is a call and a batch of its own, as a
// program's are.
struct Book : om::Machine {
    Book() : Machine({1, 1}) { start_calculation(100); }
    std::uint64_t calls = 0;
    om::Instruction call(const char* key) {
        om::Instruction terms{key, key};
        terms.batch = terms.call = ++calls;
        return terms;
    }
    void buy(om::Steps units, const char* id = "lot") {
        place(quote(call(id), om::Side::Buy, units, {}));
    }
    // It starts at the first price after its call.
    void trail(const char* key, om::Steps units, double distance, om::Scope scope = {}) {
        place_price(call(key), om::Side::Sell,
                    {om::Price::Trail, std::numeric_limits<double>::quiet_NaN(), distance}, units,
                    std::move(scope), true);
    }
    void close_one_at(double level) {
        place_price(call("far"), om::Side::Sell, {om::Price::Limit, level}, 1, om::Scope{}, true);
    }
};

// The best price is 101, so the stop is 99. One that began again there would sell the
// other unit at 97.
void the_machine_keeps_one() {
    Book book;
    book.buy(2);
    REQUIRE(book.jump(100).size() == 1 && book.held() == 2);
    book.trail("trail", 1, 2);
    book.close_one_at(1000);
    CHECK(book.jump(101).empty());
    const auto fills = book.point(99);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "trail" && fills[0].steps == 1 && fills[0].price == 99);
    CHECK(book.point(97).empty() && book.held() == 1);
}

// The same trail, and behind its sale two more units are bought at 99. A trail that still
// stood would start there and sell one of them at 97.
void the_next_lot_stays() {
    Book book;
    book.buy(2);
    REQUIRE(book.jump(100).size() == 1);
    book.trail("trail", 1, 2);
    CHECK(book.jump(101).empty() && book.point(99).size() == 1);
    CHECK(book.cover().empty() && book.exit_count() == 0);
    book.buy(2);
    REQUIRE(book.jump(99).size() == 1 && book.held() == 3);
    CHECK(book.point(97).empty() && book.held() == 3);
}

// A trail for three on a list that names one of two lots. That lot has two units, and no
// other can come to the list. So whoever takes the turn says that nothing is left of the
// order. It is over, on the other lot as well.
void its_lot_has_less() {
    Book book;
    book.buy(2, "5");
    book.buy(2, "6");
    REQUIRE(book.jump(100).size() == 2);
    om::Scope list;
    list.set = std::make_shared<om::Openings>(om::Openings{{5}});
    list.complete = true;
    book.trail("trail", 3, 2, list);
    CHECK(book.jump(101).empty());
    bool over = false;
    const auto fills = book.point(99, false, [&](const om::Order& order, double, double price,
            const om::Machine::Preferred& first, const om::Machine::Take& take, std::size_t) {
        if (!std::exchange(over, true)) take({order.steps, 0}, price, first, order.terms.highest, {});
    });
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].steps == 2 && book.held() == 2);
    CHECK(book.cover().empty() && book.exit_count() == 0);
}

// Two trails on one lot of ten, both from 110. The first sells four at 108. The second
// asks for ten, five points behind. It finds 10 - 4 = 6 at 105, and opens nothing.
void the_trail_beside_it() {
    Book book;
    book.buy(10);
    REQUIRE(book.jump(100).size() == 1);
    book.trail("near", 4, 2);
    book.trail("wide", 10, 5);
    CHECK(book.jump(110).empty());
    const auto first = book.point(108);
    REQUIRE(first.size() == 1);
    CHECK(first[0].terms.key == "near" && first[0].steps == 4);
    const auto second = book.point(105);
    REQUIRE(second.size() == 1);
    CHECK(second[0].terms.key == "wide" && second[0].steps == 6 && second[0].opened == 0);
    CHECK(book.lots().empty());
}

} // namespace

int main() {
    test("a program", a_program_keeps_one);
    test("no units named at a trail's turn", [] { no_units_named(false); });
    test("no units named at once", [] { no_units_named(true); });
    test("the rest is one order", the_rest_is_one_order);
    test("the machine alone", the_machine_keeps_one);
    test("the next lot stays", the_next_lot_stays);
    test("its lot has less", its_lot_has_less);
    test("the trail beside it", the_trail_beside_it);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
