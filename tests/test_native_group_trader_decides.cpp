// SPDX-License-Identifier: Apache-2.0
// "What happens to the others of a group is what the order that traded names,
// whatever they name." (docs/pages/native-engine.md)
//
// Every row runs with another order that names the same effect and with one that
// names the other effect. The trades are the same, and version 1.16.0 trades
// them too, apart from the one row that says so.
//
// Distances count from 100 in favour of the position: -2 is 98 beside a long
// position and 102 beside a short one. Every row runs as both.
#include "native_current_fixture.hpp"
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;
namespace om = pineforge::order_machine;

namespace {

constexpr auto ends = no::GroupEffect::Cancel;
constexpr auto lowers = no::GroupEffect::Reduce;

// One bar: the price goes straight from one distance to the other.
struct Stretch {
    double from, to;
};

struct Book : Host {
    explicit Book(double side) : side(side) {}

    const double side;

    double at(double distance) const { return 100 + side * distance; }

    // Orders of one member leave each other alone, so each is a member of its own.
    no::RequestHandle send(no::Request request, no::Trigger trigger, std::int64_t member,
                           no::GroupEffect effect) {
        request.trigger = std::move(trigger);
        request.group = no::Member{7, member, effect};
        return put(*this, request);
    }
};

void play(Book& book, const std::vector<Stretch>& path) {
    auto setup = spec("group-trader-decides");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(book.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& stretch : path) {
        const double open = book.at(stretch.from), close = book.at(stretch.to);
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + static_cast<std::int64_t>(bars.size()) * 60000});
    }
    book.run(bars.data(), static_cast<int>(bars.size()));
    completed(book);
}

// The units that a fill closes and opens, and its distance.
struct Traded {
    no::RequestHandle order;
    double closed, opened, distance;
};

std::vector<no::ExecutionAppliedEvent> check_fills(const Book& book, const std::vector<Traded>& expected) {
    auto fills = events<no::ExecutionAppliedEvent>(book);
    if (fills.size() != expected.size())
        std::printf("  %s: %zu fills, expected %zu\n", scenario, fills.size(), expected.size());
    REQUIRE(fills.size() == expected.size());
    for (std::size_t i = 0; i < fills.size(); ++i) {
        CHECK(fills[i].handle() == expected[i].order);
        near(fills[i].closed_units, expected[i].closed);
        near(fills[i].opened_units, book.side * expected[i].opened);
        near(fills[i].resolved_price, book.at(expected[i].distance));
    }
    return fills;
}

void check_ended(const Book& book, const no::RequestHandle& order, const no::ExecutionAppliedEvent& fill) {
    CHECK(events<no::ReservationReducedEvent>(book).empty());
    const auto gone = events<no::CancelledEvent>(book);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == order && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fill.ordinal);
}

void check_lowered(const Book& book, const no::RequestHandle& order, const no::ExecutionAppliedEvent& fill,
                   double before, double taken) {
    CHECK(events<no::CancelledEvent>(book).empty());
    const auto cuts = events<no::ReservationReducedEvent>(book);
    REQUIRE(cuts.size() == 1);
    CHECK(cuts[0].recipient == order && cuts[0].cause.ordinal == fill.ordinal);
    near(cuts[0].before.q, before);
    near(cuts[0].actual_deduction, taken);
}

// Two units open at -1 and five at -3, and one bar passes both prices. The first
// order leaves 5 - 2 = 3 units of the second one, or nothing.
void two_openings(double side, no::GroupEffect first_effect, no::GroupEffect second_effect) {
    Book book(side);
    no::RequestHandle first, second;
    book.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        first = book.send(tx(2 * side, "two"), no::Limit{book.at(-1)}, 1, first_effect);
        second = book.send(tx(5 * side, "five"), no::Limit{book.at(-3)}, 2, second_effect);
    };
    play(book, {{0, 0}, {0, -4}, {-4, -4}});
    if (first_effect == ends) {
        const auto fills = check_fills(book, {{first, 0, 2, -1}});
        check_ended(book, second, fills[0]);
        near(book.physical_position().signed_units, 2 * side);
    } else {
        const auto fills = check_fills(book, {{first, 0, 2, -1}, {second, 0, 3, -3}});
        check_lowered(book, second, fills[0], 5, 2);
        near(book.physical_position().signed_units, 5 * side); // 2 + 3
    }
}

// Four units are held. A stop closes two at -2 and ends the target for two at 3,
// so 4 - 2 = 2 stay when the price gets there.
void stop_ends_the_target(double side, no::GroupEffect target_effect) {
    Book book(side);
    no::RequestHandle entry, stop, target;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(4 * side, "entry"));
        if (h.calculations != 2) return;
        stop = book.send(reduce(2, "stop"), no::Stop{book.at(-2)}, 1, ends);
        target = book.send(reduce(2, "target"), no::Limit{book.at(3)}, 2, target_effect);
    };
    play(book, {{0, 0}, {0, 0}, {0, -3}, {-3, 4}, {4, 4}});
    const auto fills = check_fills(book, {{entry, 0, 4, 0}, {stop, 2, 0, -2}});
    check_ended(book, target, fills[1]);
    near(book.physical_position().signed_units, 2 * side);
}

// Four units are held. The target closes two at 3 and leaves 4 - 2 = 2 units of
// the stop at -2. Three more units open at 4. The stop closes the last two of the
// first four and none of those three: 4 - 2 + 3 - 2 = 3.
void target_lowers_the_stop(double side, no::GroupEffect stop_effect) {
    Book book(side);
    no::RequestHandle entry, target, stop, more;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(4 * side, "entry"));
        if (h.calculations == 2) {
            target = book.send(reduce(2, "target"), no::Limit{book.at(3)}, 1, lowers);
            stop = book.send(reduce(4, "stop"), no::Stop{book.at(-2)}, 2, stop_effect);
        }
        if (h.calculations == 3) more = put(h, tx(3 * side, "more"));
    };
    play(book, {{0, 0}, {0, 0}, {0, 4}, {4, -3}, {-3, -3}});
    const auto fills = check_fills(
        book, {{entry, 0, 4, 0}, {target, 2, 0, 3}, {more, 0, 3, 4}, {stop, 2, 0, -2}});
    check_lowered(book, stop, fills[1], 4, 2);
    near(book.physical_position().signed_units, 3 * side);
}

// Two units are held, and a target closes one of them at 2. The stop at -5 is
// for everything. A target that ends the others ends it: one unit stays. "An
// order for everything has no units to lose" (docs/pages/native-engine.md), so a
// target that lowers the others leaves it, and it closes the last unit. Version
// 1.16.0 ended it there too.
void target_beside_a_stop_for_everything(double side, no::GroupEffect target_effect,
                                         no::GroupEffect stop_effect, bool bound) {
    Book book(side);
    no::RequestHandle entry, target, stop;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(2 * side, "entry"));
        if (h.calculations != 2) return;
        target = book.send(reduce(1, "target"), no::Limit{book.at(2)}, 1, target_effect);
        auto request = flat("stop");
        if (bound) request.owner = no::BindOpening{entry, h.cycle()};
        stop = book.send(request, no::Stop{book.at(-5)}, 2, stop_effect);
    };
    play(book, {{0, 0}, {0, 0}, {0, 3}, {3, -6}});
    if (target_effect == ends) {
        const auto fills = check_fills(book, {{entry, 0, 2, 0}, {target, 1, 0, 2}});
        check_ended(book, stop, fills[1]);
        near(book.physical_position().signed_units, side);
    } else {
        check_fills(book, {{entry, 0, 2, 0}, {target, 1, 0, 2}, {stop, 1, 0, -5}});
        CHECK(events<no::ReservationReducedEvent>(book).empty());
        CHECK(events<no::CancelledEvent>(book).empty());
        near(book.physical_position().signed_units, 0);
    }
}

// The order machine alone: two units open at -1 and five at -3 under one name. A
// script's two kinds are two groups, "The same name with the other kind is
// another group" (docs/order-machine.md), so all five open. A program's two
// kinds are one group: `second` units are left of the five.
void one_name(double side, om::Group::Kind first, om::Group::Kind other, int second) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const auto with = side > 0 ? om::Side::Buy : om::Side::Sell;
    om::Machine book({1, 1});
    book.start_calculation(100);
    book.place(book.quote({"two", "two", om::From::NextPoint, {first, "7"}}, with, 2,
                          {om::Price::Limit, at(-1)}));
    book.place(book.quote({"five", "five", om::From::NextPoint, {other, "7"}}, with, 5,
                          {om::Price::Limit, at(-3)}));
    REQUIRE(book.jump(at(-1)).size() == 1 && std::abs(book.held()) == 2);
    CHECK(book.jump(at(-3)).size() == (second ? 1u : 0u));
    CHECK(std::abs(book.held()) == 2 + second);
}

} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const auto row = [side](const std::string& name, const auto& run) {
            const std::string label = (side > 0 ? "long, " : "short, ") + name;
            test(label.c_str(), run);
        };
        for (const auto other : {ends, lowers}) {
            const std::string beside = other == ends ? " beside one that ends" : " beside one that lowers";
            row("an opening that lowers" + beside, [&] { two_openings(side, lowers, other); });
            row("an opening that ends" + beside, [&] { two_openings(side, ends, other); });
            row("a stop that ends" + beside, [&] { stop_ends_the_target(side, other); });
            row("a target that lowers" + beside, [&] { target_lowers_the_stop(side, other); });
            for (const bool bound : {false, true}) {
                const std::string all = beside + (bound ? ", for its whole entry" : ", for everything");
                row("a target that ends" + all,
                    [&] { target_beside_a_stop_for_everything(side, ends, other, bound); });
                row("a target that lowers" + all,
                    [&] { target_beside_a_stop_for_everything(side, lowers, other, bound); });
            }
        }
        row("a script's name in two kinds, cancel first",
            [&] { one_name(side, om::Group::Cancel, om::Group::Reduce, 5); });
        row("a script's name in two kinds, reduce first",
            [&] { one_name(side, om::Group::Reduce, om::Group::Cancel, 5); });
        row("a program's group, one that ends first",
            [&] { one_name(side, om::Group::Cancel, om::Group::ReduceAll, 0); });
        row("a program's group, one that lowers first",
            [&] { one_name(side, om::Group::ReduceAll, om::Group::Cancel, 3); }); // 5 - 2
    }
    std::printf("test_native_group_trader_decides: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
