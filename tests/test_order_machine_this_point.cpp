// SPDX-License-Identifier: Apache-2.0
// "`AtArmPrint` (default) lets a leg match at that very cursor if the print already
// satisfies its level." (docs/pages/native-engine.md) That is for the round in which the
// entry trades. Behind it the leg waits like any other order at a price, and a price
// between the legs reaches none of them.
//
// The prices are our own. Every row runs for a long position and, mirrored about 100,
// for a short one.
#include "native_current_fixture.hpp"
#include "../src/native_execution_consumer.hpp"

#include <array>
#include <optional>
#include <string>
#include <utility>

namespace {
using namespace r4_test;
namespace om = pineforge::order_machine;
using om::From;
using om::Price;

struct Book : om::Machine {
    using Machine::place_price;
    explicit Book(double way)
        : Machine({1, 1}), side(way) { start_calculation(100); }
    double side;
    double at(double distance) const { return 100 + side * distance; }

    // An entry trades one unit at 100, and `then` is sent in its turn.
    template<class Then> om::Fills entry(Then then) {
        const auto way = side > 0 ? om::Side::Buy : om::Side::Sell;
        place(quote({"entry", "entry"}, way, 1, {}));
        return jump(100, [&](const om::Order& order, double raw, double price, const Preferred& first,
                             const Take& take, std::size_t left) {
            as_placed(order, raw, price, first, take, left);
            if (order.terms.key == "entry") then();
        });
    }
    bool quiet() { return Machine::quiet(100, 100); }
};

// The machine alone. A limit that the price has already reached trades in the round of
// the entry if it is sent for this very point, and at the next price if it isn't. One
// that is far away waits, and a price that reaches nothing is quiet beside it.
void leg(double side, Price::Kind kind, double distance, From from) {
    Book book(side);
    const auto fills = book.entry([&] {
        const auto way = side > 0 ? om::Side::Sell : om::Side::Buy;
        book.place_price({"leg", "leg", from}, way, {kind, book.at(distance)}, 1);
    });
    const bool reached = distance < 0 && kind == Price::Limit;
    const bool now = reached && from == From::ThisPoint;
    CHECK(fills.size() == (now ? 2u : 1u));
    CHECK(book.held() == (now ? 0 : side));
    CHECK(book.orders().size() == (now ? 0u : 1u));
    for (const auto& order : book.orders()) CHECK(order.terms.from == From::NextPoint);
    CHECK(book.quiet() == (now || !reached));
    if (now) return;
    // It trades at its level, the reached one at the next price.
    const auto later = book.jump(reached ? 100 : book.at(distance));
    REQUIRE(later.size() == 1);
    CHECK(later[0].price == (reached ? 100 : book.at(distance)));
    CHECK(book.held() == 0);
}

// However many are sent for this point, each has its turn there. The first of the three
// closes the entry's unit, the others trade the way they were sent.
void legs(double side) {
    Book book(side);
    const auto fills = book.entry([&] {
        const auto way = side > 0 ? om::Side::Sell : om::Side::Buy;
        for (const char* name : {"one", "two", "three"})
            book.place_price({name, name, From::ThisPoint}, way, {Price::Limit, book.at(-1)}, 1);
    });
    CHECK(fills.size() == 4);
    CHECK(book.held() == -2 * side);
    CHECK(book.orders().empty());
}

// The same for a trail, which is an exit of each lot. It starts at 110 and sells three
// points behind the best price: 112 - 3 = 109.
void trail(double side) {
    Book book(side);
    book.entry([&] {
        om::Cover exit{{"trail", "trail", From::ThisPoint}, {"entry"}, QuantityIntent::all(),
                       {{Price::Trail, book.at(10), false, 3}}};
        book.protect(std::move(exit));
    });
    REQUIRE(book.cover().size() == 1 && book.lots().size() == 1 && book.lots()[0].exits.size() == 1);
    CHECK(book.cover()[0].terms.from == From::NextPoint);
    CHECK(book.lots()[0].exits[0].terms.from == From::NextPoint);
    CHECK(book.jump(book.at(12)).empty());
    const auto later = book.jump(book.at(9));
    REQUIRE(later.size() == 1);
    CHECK(later[0].price == book.at(9) && book.held() == 0);
}

// A close of the whole position that waits for the entry. The other one ends with its fill.
no::RequestHandle put_leg(Host& h, const no::RequestHandle& entry, const char* label, no::Trigger trigger,
                          std::int64_t member) {
    auto request = flat(label);
    request.trigger = std::move(trigger);
    request.owner = no::WaitForApplied{entry};
    request.group = no::Member{1, member, no::GroupEffect::Cancel};
    return put(h, request);
}

std::optional<From> word(const Host& h, const no::RequestHandle& leg) {
    for (const auto& order : NativeExecutionConsumer::bound(h).order_state()->orders)
        if (order.terms.key == std::to_string(leg.incarnation)) return order.terms.from;
    return std::nullopt;
}

// A program sends a stop and a target with its entry. The entry trades right after the
// first calculation, or inside it when the program trades it at once. Neither leg says
// "this point" from then on, and the target closes the position at 110.
void bracket(double side, bool at_once) {
    Host host;
    no::RequestHandle entry, stop, target;
    const auto at = [side](double distance) { return 100 + side * distance; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            entry = put(h, tx(side, "entry"));
            stop = put_leg(h, entry, "stop", no::Stop{at(-10)}, 1);
            target = put_leg(h, entry, "target", no::Limit{at(10)}, 2);
            if (at_once) apply(h, entry);
        }
        if (h.calculations > 3 || (h.calculations == 1 && !at_once)) return;
        CHECK(word(h, stop) == From::NextPoint);
        CHECK(word(h, target) == From::NextPoint);
    };
    run(host, spec("this-point"), {100, 100, at(5), at(10)});
    completed(host);
    CHECK(host.calculations == 4);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == entry && fills[0].resolved_price == 100);
    CHECK(fills[1].handle() == target && fills[1].resolved_price == at(10));
    CHECK(fills[1].closed_units == 1);
    CHECK(host.physical_position().signed_units == 0);
}

// The same, with a target one point behind 100: the price has reached it before the
// program trades the entry at once. "Behind a bar's closing calculation only market orders
// trade: an order at a price has its first turn at the next opening"
// (docs/pages/native-engine.md). So it trades there at 100, in a run with a round behind
// that calculation and in one without. 1.16.0 did the same.
void reached_already(double side, NativeCloseExecution close) {
    Host host;
    no::RequestHandle stop, target;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        const auto entry = put(h, tx(side, "entry"));
        stop = put_leg(h, entry, "stop", no::Stop{100 - side * 10}, 1);
        target = put_leg(h, entry, "target", no::Limit{100 - side}, 2);
        apply(h, entry);
        CHECK(word(h, target) == From::NextPoint);
        CHECK(h.physical_position().signed_units == side);
    };
    auto setup = spec("reached-already");
    setup.close_execution = close;
    run(host, setup, {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == target && fills[1].resolved_price == 100);
    CHECK(fills[1].interval_index() == 1);
    const auto ended = events<no::CancelledEvent>(host);
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].handle() == stop && ended[0].reason == no::CancelReason::Group);
    CHECK(host.physical_position().signed_units == 0);
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string way = side > 0 ? "long, " : "short, ";
        const auto row = [&](const char* name, const auto& play) { test((way + name).c_str(), play); };
        row("a limit reached already, for this point", [&] { leg(side, Price::Limit, -1, From::ThisPoint); });
        row("a limit reached already, from the next point on",
            [&] { leg(side, Price::Limit, -1, From::NextPoint); });
        row("three limits reached already, for this point", [&] { legs(side); });
        row("a far target, for this point", [&] { leg(side, Price::Limit, 10, From::ThisPoint); });
        row("a far stop, for this point", [&] { leg(side, Price::Stop, -10, From::ThisPoint); });
        row("a trail that starts far away, for this point", [&] { trail(side); });
        row("a program's stop and target", [&] { bracket(side, false); });
        row("a program's stop and target, the entry traded at once", [&] { bracket(side, true); });
        row("a target reached already, the entry traded at once, a round behind the calculation",
            [&] { reached_already(side, NativeCloseExecution::AfterCalculation); });
        row("a target reached already, the entry traded at once, no such round",
            [&] { reached_already(side, NativeCloseExecution::NextEligiblePoint); });
    }
    if (failures) std::printf("%d of %d checks failed\n", failures, checks);
    return failures ? 1 : 0;
}
