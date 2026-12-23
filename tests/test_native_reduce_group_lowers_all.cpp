// SPDX-License-Identifier: Apache-2.0
// "GroupEffect::Reduce takes the fill's units off every one of them" (the others
// of the group), "whatever its side, also of one that the same price has reached.
// An order for everything has no units to lose, so a Reduce fill leaves it
// standing. The cut changes the units and nothing else: the order keeps its place
// in the queue."
// (docs/pages/native-engine.md)
//
// Version 1.16.0 trades the same, apart from the two programs that say so.
//
// Distances count from 100 in favour of the position: -5 is 95 beside a long
// position and 105 beside a short one. Every row runs as both.
#include "native_current_fixture.hpp"
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;
namespace om = pineforge::order_machine;

namespace {

// One bar: the price goes straight from one distance to the other.
struct Stretch {
    double from, to;
};

struct Book : Host {
    explicit Book(double side) : side(side) {}

    const double side;

    double at(double distance) const { return 100 + side * distance; }

    // Orders of one member leave each other alone, so each is a member of its own.
    no::RequestHandle send(no::Request request, no::Trigger trigger, std::int64_t member) {
        request.trigger = std::move(trigger);
        request.group = no::Member{7, member, no::GroupEffect::Reduce};
        return put(*this, request);
    }

    // The roster's close asks for all that its roster holds.
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
};

void play(Book& book, const std::vector<Stretch>& path) {
    auto setup = spec("reduce-group-lowers-all");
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

// The group acts once: this fill takes `taken` units off the order's `before`.
void check_cut(const Book& book, const no::RequestHandle& order, const no::ExecutionAppliedEvent& fill,
               double before, double taken) {
    const auto cuts = events<no::ReservationReducedEvent>(book);
    REQUIRE(cuts.size() == 1);
    CHECK(cuts[0].recipient == order && cuts[0].cause.ordinal == fill.ordinal);
    near(cuts[0].before.q, before);
    near(cuts[0].actual_deduction, taken);
}

struct Close {
    const char* name;
    no::Trigger (*trigger)(const Book&);
    std::vector<Stretch> rest;  // the bars behind the purchase
    double distance;            // where the close trades
};

const Close closes[] = {
    {"a stop", [](const Book& book) -> no::Trigger { return no::Stop{book.at(-5)}; }, {{3, -6}}, -5},
    // It follows the best price by 4: 3 - 4 = -1.
    {"a trail that has started", [](const Book&) -> no::Trigger { return no::Trail{4, std::nullopt}; },
     {{3, -6}}, -1},
    // It starts at 6 and follows the best price by 4: 8 - 4 = 4.
    {"a trail that has not started", [](const Book& book) -> no::Trigger { return no::Trail{4, book.at(6)}; },
     {{3, 8}, {8, -6}}, 4},
};

// Two units are held, and a close for two stands beside a purchase of one at 2.
// The purchase takes one unit off the close, which works on and closes
// 2 - 1 = 1 at its own price. Held are then 2 + 1 - 1 = 2.
void close_beside_a_purchase(double side, const Close& close, bool bound) {
    Book book(side);
    no::RequestHandle entry, exit, more;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(2 * side, "entry"));
        if (h.calculations != 2) return;
        auto request = reduce(2, "close");
        if (bound) request.owner = no::BindOpening{entry, h.cycle()};
        exit = book.send(request, close.trigger(book), 1);
        more = book.send(tx(side, "more"), no::Stop{book.at(2)}, 2);
    };
    // The program's first look at the close after the cut.
    book.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != more) return;
        const auto live = h.native_working_request(exit);
        const auto* left = live ? std::get_if<no::RemainingProjectionUnits>(&live->remaining) : nullptr;
        CHECK(left && left->q == 1);
    };
    std::vector<Stretch> path{{0, 0}, {0, 0}, {0, 3}};
    path.insert(path.end(), close.rest.begin(), close.rest.end());
    play(book, path);
    const auto fills = check_fills(
        book, {{entry, 0, 2, 0}, {more, 0, 1, 2}, {exit, 1, 0, close.distance}});
    check_cut(book, exit, fills[1], 2, 1);
    CHECK(events<no::CancelledEvent>(book).empty());
    near(book.physical_position().signed_units, 2 * side);
}

// The purchase stands at -2, on the way to the stop at -5. One stretch meets
// both: the stop has 2 - 1 = 1 unit left when the price gets there.
void purchase_on_the_way(double side) {
    Book book(side);
    no::RequestHandle entry, stop, more;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(2 * side, "entry"));
        if (h.calculations != 2) return;
        stop = book.send(reduce(2, "stop"), no::Stop{book.at(-5)}, 1);
        more = book.send(tx(side, "more"), no::Limit{book.at(-2)}, 2);
    };
    play(book, {{0, 0}, {0, 0}, {0, -6}});
    const auto fills = check_fills(book, {{entry, 0, 2, 0}, {more, 0, 1, -2}, {stop, 1, 0, -5}});
    check_cut(book, stop, fills[1], 2, 1);
    near(book.physical_position().signed_units, 2 * side);
}

// From flat, an order for one stands at 2 and one for two the other way at -3.
// The first opens one unit. The 2 - 1 = 1 left of the second is the stop of that
// position and closes it.
void breakout_from_flat(double side) {
    Book book(side);
    no::RequestHandle with, against;
    book.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        with = book.send(tx(side, "with"), no::Stop{book.at(2)}, 1);
        against = book.send(tx(-2 * side, "against"), no::Stop{book.at(-3)}, 2);
    };
    play(book, {{0, 0}, {0, 3}, {3, -4}});
    const auto fills = check_fills(book, {{with, 0, 1, 2}, {against, 1, 0, -3}});
    check_cut(book, against, fills[0], 2, 1);
    near(book.physical_position().signed_units, 0);
}

// A gap to 5 reaches two purchases at once. The first one, sent first and farther
// away, trades one unit. Nothing is left of a second one for one unit, and one
// unit of a second one for two.
void two_purchases_in_one_gap(double side, double units) {
    Book book(side);
    no::RequestHandle first, second;
    book.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        first = book.send(tx(side, "first"), no::Stop{book.at(3)}, 1);
        second = book.send(tx(units * side, "second"), no::Stop{book.at(2)}, 2);
    };
    play(book, {{0, 0}, {5, 5}});
    std::vector<Traded> expected{{first, 0, 1, 5}};
    if (units > 1) expected.push_back({second, 0, units - 1, 5});
    const auto fills = check_fills(book, expected);
    check_cut(book, second, fills[0], units, 1);
    const auto gone = events<no::CancelledEvent>(book);
    REQUIRE(gone.size() == (units > 1 ? 0u : 1u));
    if (!gone.empty()) {
        CHECK(gone[0].handle() == second && gone[0].reason == no::CancelReason::Group);
        CHECK(gone[0].cause && gone[0].cause->ordinal == fills[0].ordinal);
    }
    near(book.physical_position().signed_units, units * side);
}

// The stop is for everything, so it has no fixed units to lose when the target
// trades. It closes what is left. Version 1.16.0 ended it with the target.
void target_beside_a_stop_for_everything(double side, bool bound) {
    const struct {
        double held, part, profit, loss;
    } cases[] = {
        {2, 1, 2, -5},  // 2 - 1 = 1 at the stop.
        // Long: four at 100 + 4 = 104, then 10 - 4 = 6 at 100 - 4 = 96.
        // Short: four at 96, then six at 104.
        {10, 4, 4, -4},
    };
    for (const auto& row : cases) {
        Book book(side);
        no::RequestHandle entry, target, stop;
        book.calculation = [&](Host& h) {
            if (h.calculations == 1) entry = put(h, tx(row.held * side, "entry"));
            if (h.calculations != 2) return;
            target = book.send(reduce(row.part, "target"), no::Limit{book.at(row.profit)}, 1);
            auto request = flat("stop");
            if (bound) request.owner = no::BindOpening{entry, h.cycle()};
            stop = book.send(request, no::Stop{book.at(row.loss)}, 2);
        };
        const double high = row.profit + 1;
        play(book, {{0, 0}, {0, 0}, {0, high}, {high, row.loss - 1}});
        check_fills(book, {{entry, 0, row.held, 0}, {target, row.part, 0, row.profit},
                           {stop, row.held - row.part, 0, row.loss}});
        CHECK(events<no::ReservationReducedEvent>(book).empty());
        CHECK(events<no::CancelledEvent>(book).empty());
        near(book.physical_position().signed_units, 0);
    }
}

// Here the target closes both units. The stop for everything "ends when the position
// it covered goes flat" (CHANGELOG.md), and the fill of another member of its group
// has made it flat. The next position keeps its unit at -5.
void stop_for_everything_ends_with_its_position(double side) {
    Book book(side);
    no::RequestHandle entry, target, stop, next;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(2 * side, "entry"));
        if (h.calculations == 2) {
            target = book.send(reduce(2, "target"), no::Limit{book.at(2)}, 1);
            stop = book.send(flat("stop"), no::Stop{book.at(-5)}, 2);
        }
        if (h.calculations == 3) next = put(h, tx(side, "next"));
    };
    play(book, {{0, 0}, {0, 0}, {0, 3}, {3, -6}});
    const auto fills = check_fills(book, {{entry, 0, 2, 0}, {target, 2, 0, 2}, {next, 0, 1, 3}});
    const auto gone = events<no::CancelledEvent>(book);
    REQUIRE(gone.size() == 1);
    // expectation corrected: OwnerGone -> Group, because "Group comes first: the fill
    // of another member ended it, also by taking its lots"
    // (include/pineforge/native_order.hpp), as in version 1.16.0.
    CHECK(gone[0].handle() == stop && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[1].ordinal);
    near(book.physical_position().signed_units, side);
}

// Half of what is held is a number only when it trades. Held are 2 + 1 = 3 units
// then. Half of them is 1.5, and the purchase's one unit comes off that: 0.5.
void half_beside_a_purchase(double side) {
    Book book(side);
    no::RequestHandle entry, half, more;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(2 * side, "entry"));
        if (h.calculations != 2) return;
        half = book.send({no::Reduce{no::ScopeFraction{0.5}}, "half", ""}, no::Stop{book.at(-5)}, 1);
        more = book.send(tx(side, "more"), no::Stop{book.at(2)}, 2);
    };
    play(book, {{0, 0}, {0, 0}, {0, 3}, {3, -6}});
    check_fills(book, {{entry, 0, 2, 0}, {more, 0, 1, 2}, {half, 0.5, 0, -5}});
    const auto sizes = events<no::TermsResolvedEvent>(book);
    REQUIRE(sizes.size() == 1);
    CHECK(sizes[0].handle() == half);
    near(sizes[0].pending_total, 1);
    near(sizes[0].effective_deduction, 1);
    near(book.physical_position().signed_units, 2.5 * side);
}

// What two purchases take is added up until the half gets its size. Held are then
// 4 + 1 + 1 = 6 units. Half of them is 3, less 2 is 1.
void half_beside_two_purchases(double side) {
    Book book(side);
    no::RequestHandle entry, half, first, second;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(4 * side, "entry"));
        if (h.calculations != 2) return;
        half = book.send({no::Reduce{no::ScopeFraction{0.5}}, "half", ""}, no::Stop{book.at(-5)}, 1);
        first = book.send(tx(side, "first"), no::Stop{book.at(2)}, 2);
        second = book.send(tx(side, "second"), no::Stop{book.at(3)}, 2);
    };
    play(book, {{0, 0}, {0, 0}, {0, 4}, {4, -6}});
    check_fills(book, {{entry, 0, 4, 0}, {first, 0, 1, 2}, {second, 0, 1, 3}, {half, 1, 0, -5}});
    const auto sizes = events<no::TermsResolvedEvent>(book);
    REQUIRE(sizes.size() == 1);
    near(sizes[0].pending_total, 2);
    near(book.physical_position().signed_units, 5 * side);
}

// A roster's close asks for the two units of its roster when it trades. The
// purchase is not on the roster, but it is in the group: 2 - 1 = 1.
void roster_beside_a_purchase(double side) {
    Book book(side);
    no::CohortHandle roster{};
    no::RequestHandle entry, close, more;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            entry = put(h, tx(2 * side, "entry"));
            h.cohort_add(roster, entry);
        }
        if (h.calculations != 2) return;
        no::Request request{no::HostSized{no::HostSizedKind::Close, {}}, "close", ""};
        request.owner = no::BindCohort{roster};
        close = book.send(request, no::Stop{book.at(-5)}, 1);
        more = book.send(tx(side, "more"), no::Stop{book.at(2)}, 2);
    };
    play(book, {{0, 0}, {0, 0}, {0, 3}, {3, -6}});
    check_fills(book, {{entry, 0, 2, 0}, {more, 0, 1, 2}, {close, 1, 0, -5}});
    CHECK(events<no::CancelledEvent>(book).empty());
    near(book.physical_position().signed_units, 2 * side);
}

// "An exit waiting for its parent has no lot yet and receives no group
// adjustment" (docs/pages/native-engine.md). The purchase at 2 leaves the child
// alone. Its entry buys two units at -2, and it closes both at -5. Held is then
// the purchase's one unit. Version 1.16.0 lowered the child too.
void child_that_waits(double side) {
    Book book(side);
    no::RequestHandle entry, child, more;
    book.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto opening = tx(2 * side, "entry");
        opening.trigger = no::Limit{book.at(-2)};
        entry = put(h, opening);
        no::Request request{no::Reduce{no::OwnerOpenedUnits{}}, "child", ""};
        request.owner = no::WaitForApplied{entry};
        child = book.send(request, no::Stop{book.at(-5)}, 1);
        more = book.send(tx(side, "more"), no::Stop{book.at(2)}, 2);
    };
    play(book, {{0, 0}, {0, 3}, {3, -6}});
    check_fills(book, {{more, 0, 1, 2}, {entry, 0, 2, -2}, {child, 2, 0, -5}});
    CHECK(events<no::ReservationReducedEvent>(book).empty());
    CHECK(events<no::CancelledEvent>(book).empty());
    near(book.physical_position().signed_units, side);
}

// Two closes stand at 3. The older one is for two units, and the purchase at -2
// takes one off it. It still trades before the younger one, which is in no group.
void lowered_order_keeps_its_place(double side) {
    Book book(side);
    no::RequestHandle entry, older, younger, more;
    book.calculation = [&](Host& h) {
        if (h.calculations == 1) entry = put(h, tx(2 * side, "entry"));
        if (h.calculations != 2) return;
        older = book.send(reduce(2, "older"), no::Limit{book.at(3)}, 1);
        auto request = reduce(1, "younger");
        request.trigger = no::Limit{book.at(3)};
        younger = put(h, request);
        more = book.send(tx(side, "more"), no::Limit{book.at(-2)}, 2);
    };
    play(book, {{0, 0}, {0, 0}, {0, -3}, {-3, 4}});
    const auto fills = check_fills(
        book, {{entry, 0, 2, 0}, {more, 0, 1, -2}, {older, 1, 0, 3}, {younger, 1, 0, 3}});
    check_cut(book, older, fills[1], 2, 1);
    near(book.physical_position().signed_units, side);
}

// The order machine's two kinds of such a group, side by side: two units held, a
// stop for two and a purchase of one. In a script's group the purchase ends the
// stop: "Take the other side to zero" (docs/order-machine.md). In a program's
// group one unit is left of it.
void machine_groups(double side, om::Group::Kind kind, int left) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const auto with = side > 0 ? om::Side::Buy : om::Side::Sell;
    const auto against = side > 0 ? om::Side::Sell : om::Side::Buy;
    om::Machine book({1, 1});
    book.start_calculation(100);
    book.place(book.quote({"lot", "lot"}, with, 2, {}));
    REQUIRE(book.jump(100).size() == 1 && std::abs(book.held()) == 2);

    book.start();
    const om::Group group{kind, "7"};
    book.place(book.quote({"stop", "stop", om::From::NextPoint, group}, against, 2,
                          {om::Price::Stop, at(-5)}));
    book.place(book.quote({"more", "more", om::From::NextPoint, group}, with, 1,
                          {om::Price::Stop, at(2)}));
    REQUIRE(book.jump(at(2)).size() == 1 && std::abs(book.held()) == 3);
    const auto closed = book.jump(at(-5));
    REQUIRE(closed.size() == (left ? 1u : 0u));
    if (left) CHECK(closed[0].terms.key == "stop" && closed[0].steps == left);
    CHECK(std::abs(book.held()) == 3 - left);
}

} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const auto row = [side](const std::string& name, const auto& run) {
            const std::string label = (side > 0 ? "long, " : "short, ") + name;
            test(label.c_str(), run);
        };
        for (const auto& close : closes) {
            for (const bool bound : {false, true}) {
                row(close.name + std::string(bound ? " bound to its entry" : "") + " beside a purchase",
                    [&] { close_beside_a_purchase(side, close, bound); });
            }
        }
        row("a purchase on the way to the stop", [&] { purchase_on_the_way(side); });
        row("two orders from flat", [&] { breakout_from_flat(side); });
        row("two purchases of one unit in one gap", [&] { two_purchases_in_one_gap(side, 1); });
        row("purchases of one and two units in one gap", [&] { two_purchases_in_one_gap(side, 2); });
        row("a target beside a stop for everything",
            [&] { target_beside_a_stop_for_everything(side, false); });
        row("a target beside a bound stop for everything",
            [&] { target_beside_a_stop_for_everything(side, true); });
        row("a target for all beside a stop for everything",
            [&] { stop_for_everything_ends_with_its_position(side); });
        row("half beside a purchase", [&] { half_beside_a_purchase(side); });
        row("half beside two purchases", [&] { half_beside_two_purchases(side); });
        row("a roster's close beside a purchase", [&] { roster_beside_a_purchase(side); });
        row("a child that waits beside a purchase", [&] { child_that_waits(side); });
        row("a lowered order keeps its place", [&] { lowered_order_keeps_its_place(side); });
        row("the machine, a script's group", [&] { machine_groups(side, om::Group::Reduce, 0); });
        row("the machine, a program's group", [&] { machine_groups(side, om::Group::ReduceAll, 1); });
    }
    std::printf("test_native_reduce_group_lowers_all: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
