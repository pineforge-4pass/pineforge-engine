// SPDX-License-Identifier: Apache-2.0
// What a group's cut leaves of an order is counted as the book counts. Without
// a declared step the book counts units of 0.00000001
// (docs/pages/native-engine.md), so 0.3 less 0.27 is 3,000,000 of them. As
// binary numbers 0.3 - 0.27 is 0.02999999999999997. That is not the size the
// order trades, and cut down to whole units it is one short. Every row runs as
// a long and as its mirror image.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <cstdint>
#include <string>
#include <vector>

using namespace r4_test;

namespace {
// expectation corrected: a count times 1e-8 -> the count divided by 1e8, because a size
// "reads as the `double` next to its decimal" (docs/pages/native-engine.md, "How the
// account reckons").
double units(std::int64_t count) { return static_cast<double>(count) / 1e8; }

no::Request member(no::Request request, std::int64_t cohort, no::Trigger trigger = no::Market{}) {
    request.trigger = trigger;
    request.group = no::Member{7, cohort, no::GroupEffect::Reduce};
    return request;
}

// Orders sent by a calculation trade at the next opening. All prices mirror
// around 100.
NativeRunSpec settings() {
    auto setup = spec("group-cut-counts");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

// The host answers `size` for an opening that asks for one, and `close` for a close.
struct Sizing : Host {
    double size = 0, close = 0;
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        const auto* asked = std::get_if<no::HostSized>(&facts.definition->request.intent);
        std::optional<double> named;
        if (asked) named = asked->kind == no::HostSizedKind::Close ? close : size;
        return {facts.default_resolved_price, named, no::OpeningShape::Transact};
    }
};

no::Request host_size(double side) {
    return {no::HostSized{no::HostSizedKind::Open, side > 0 ? no::Side::Long : no::Side::Short}, "host", ""};
}

no::Request host_close() { return {no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""}; }

// 0.27 trades at market and lowers a limit for 0.3 to 3,000,000 units. The
// limit trades them: 27,000,000 + 3,000,000 = 30,000,000 are held.
void waiting_limit(double side) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        put(h, member(tx(0.3 * side, "limit"), 1, no::Limit{100 - side * 5}));
        put(h, member(tx(0.27 * side, "market"), 2));
    };
    run(host, settings(), {100, 100, 100 - side * 5});
    completed(host);
    const auto cuts = events<no::ReservationReducedEvent>(host);
    REQUIRE(cuts.size() == 1);
    const auto* left = std::get_if<no::RemainingProjectionUnits>(&cuts[0].after);
    REQUIRE(left);
    near(left->q, units(3'000'000));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    near(std::abs(fills[0].opened_units), units(27'000'000));
    // The order trades exactly what its request had left.
    CHECK(std::abs(fills[1].opened_units) == left->q);
    near(host.physical_position().signed_units, side * units(30'000'000));
}

// One unit is held. A close of 0.27 lowers a close of 0.3 at a limit to
// 3,000,000 units: 100,000,000 - 27,000,000 - 3,000,000 = 70,000,000 stay.
void waiting_close(double side) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side));
        if (h.calculations != 2) return;
        put(h, member(reduce(0.3, "limit"), 1, no::Limit{100 + side * 5}));
        put(h, member(reduce(0.27, "market"), 2));
    };
    run(host, settings(), {100, 100, 100, 100 + side * 5});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    near(fills[1].closed_units, units(27'000'000));
    near(fills[2].closed_units, units(3'000'000));
    near(host.physical_position().signed_units, side * units(70'000'000));
}

// Two market orders at one opening. The first one's 0.27 leaves 3,000,000 units
// of the second one's 0.3.
void one_opening(double side) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        put(h, member(tx(0.27 * side, "first"), 1));
        put(h, member(tx(0.3 * side, "second"), 2));
    };
    run(host, settings(), {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    near(std::abs(fills[1].opened_units), units(3'000'000));
    near(host.physical_position().signed_units, side * units(30'000'000));
}

// The host answers a size at the match, after the fill ahead of it.
void at_the_match(double side, double size, double ahead, std::int64_t left) {
    Sizing host;
    host.size = size;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        put(h, member(tx(ahead * side, "ahead"), 1));
        put(h, member(host_size(side), 2));
    };
    run(host, settings(), {100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    near(std::abs(fills[1].opened_units), units(left));
    near(host.physical_position().signed_units, side * size);
}

// A `double` can't show every cut of a large size: 2^28 less 0.00000001 is 2^28 again. But an
// order trades "the units that it names, or those worked out at its turn, less what its group
// has taken" (docs/native-settlement.md, "How a fill is booked"). So the two orders trade 2^28
// units together, also where they first take a position `against` them to zero, and a close of
// all but one of the units that they open leaves one.
void a_cut_unseen(double side, bool named, bool at_once, double against) {
    Sizing host;
    host.size = 0x1p28;
    CHECK(host.size - units(1) == host.size);
    host.calculation = [&](Host& h) {
        if (h.calculations == 1 && against > 0) put(h, tx(-side * against));
        if (h.calculations == 2) {
            const auto ahead = put(h, member(tx(side * units(1), "ahead"), 1));
            const auto large = put(h, member(named ? tx(side * host.size, "large") : host_size(side), 2));
            if (at_once) {
                apply(h, ahead);
                apply(h, large);
            }
        }
        if (h.calculations == 3) put(h, reduce(host.size - against - 1));
    };
    run(host, settings(), {100, 100, 100, 100});
    completed(host);
    near(host.physical_position().signed_units, side);
}

// Such a cut stays when the book changes its unit. While 50,000,000,000 units wait beside a
// limit for 2^36, the book counts units of 0.0000001. "Once a finer unit has room for all of
// them again, the next order brings it back" (docs/pages/native-engine.md). So when that order
// is cancelled, the limit trades in units of 0.00000001. The two orders of the group trade 2^36
// units together, and a close of all but one of them leaves one.
void a_cut_in_a_finer_unit(double side) {
    const double size = 0x1p36;
    CHECK(size - units(10) == size);
    Host host;
    no::RequestHandle beside;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            put(h, member(tx(side * size, "large"), 2, no::Limit{100 - side * 5}));
            auto other = tx(side * 5e10, "beside");
            other.trigger = no::Limit{100 - side * 50};
            beside = put(h, other);
            put(h, member(tx(side * units(10), "ahead"), 1));
        }
        if (h.calculations == 2) REQUIRE(h.cancel(beside).status == no::CancelStatus::Cancelled);
        if (h.calculations == 3) put(h, reduce(size - 1));
    };
    run(host, settings(), {100, 100, 100 - side * 5, 100 - side * 5});
    completed(host);
    near(host.physical_position().signed_units, side);
}

// Two fills of one cohort take 10,000,000 + 70,000,000 units, which is all of a
// size of 0.8. As binary numbers 0.1 + 0.7 is 0.7999999999999999.
// "When its group has taken all of it, the request ends with
// CancelReason::Group" (docs/pages/native-engine.md).
void used_up(double side) {
    Sizing host;
    host.size = 0.8;
    no::RequestHandle last;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        put(h, member(tx(0.1 * side, "first"), 1));
        put(h, member(tx(0.7 * side, "second"), 1));
        last = put(h, member(host_size(side), 2));
    };
    run(host, settings(), {100, 100});
    completed(host);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == last && gone[0].reason == no::CancelReason::Group);
    near(host.physical_position().signed_units, side * units(80'000'000));
}

// The group has ended this request, and nothing was refused.
void ended_by_its_group(const Host& host, const no::RequestHandle& last) {
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == last && gone[0].reason == no::CancelReason::Group);
}

// Past 2^53 units the cuts are subtracted as binary numbers. 100,000,000.4 less 0.1 and
// less 100,000,000.3 leaves 0.0000000149 that way. The book counts whole units and has
// none left, so no order stands for this rest, and its request ends with the fill.
void rest_without_an_order(double side) {
    Host host;
    no::RequestHandle last;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            put(h, member(tx(0.1 * side, "first"), 1));
            put(h, member(tx(100'000'000.3 * side, "second"), 1));
            last = put(h, member(tx(100'000'000.4 * side, "last"), 2));
        }
        // expectation corrected: gone in the third calculation -> in the second, right behind
        // the fill, because "The cut counts as the book does" and "when its group has taken all
        // of it, the request ends with CancelReason::Group" (docs/pages/native-engine.md).
        if (h.calculations == 2) CHECK(!h.native_working_request(last));
    };
    run(host, settings(), {100, 100, 100});
    completed(host);
    CHECK(host.calculations == 3);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 2);
    ended_by_its_group(host, last);
    near(host.physical_position().signed_units, side * 100'000'000.4);
}

NativeRunSpec tolerant() {
    auto setup = settings();
    setup.quantity_tolerance = 0.00000001;
    return setup;
}

// The last order of a group, and the size of each close beside it.
struct Spent {
    const char* name;
    no::Request last;
    no::Trigger waits;
    double size;
    int closes = 1;
    bool behind = false; // the closes were sent first
};

// Within the tolerance a close is "charged its request", and of what a cut leaves "less than
// one unit is nothing" (docs/pages/native-engine.md). The group hears of 2.0 / 3, which the
// book counts as 66,666,667 units. As binary numbers 0.66666667 - 2.0 / 3 is 0.0000000033,
// and 0.33333334 - 1.0 / 3 is 0.0000000067. Three closes of 2.0 / 3 take 200,000,001 units,
// and 2.00000001 less the three is 0.0000000100000002, for which the book has no order. The
// last order ends with the fill, and later prices find nothing to refuse.
void nothing_left(double side, const Spent& row) {
    Sizing host;
    host.size = units(66'666'667);
    host.close = row.size;
    no::RequestHandle last;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(3 * side));
        if (h.calculations == 3) CHECK(!h.native_working_request(last));
        if (h.calculations != 2) return;
        const auto send = [&] { last = put(h, member(row.last, 1, row.waits)); };
        if (!row.behind) send();
        for (int i = 0; i < row.closes; ++i) put(h, member(host_close(), 2));
        if (row.behind) send();
    };
    run(host, tolerant(), {100, 100, 100, 100 + side * 5, 100 - side * 5});
    completed(host);
    CHECK(host.calculations == 5);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == static_cast<std::size_t>(1 + row.closes));
    for (int i = 1; i <= row.closes; ++i) near(fills[i].filled_working, row.size);
    ended_by_its_group(host, last);
}

// A unit that stays is still an order: 0.66666667 less 0.66666666, and less 1.0 / 3. It trades
// at its price, and the two closes are charged 0.66666667 together.
void a_unit_left(double side, double size) {
    Sizing host;
    host.close = size;
    no::RequestHandle last;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(3 * side));
        if (h.calculations != 2) return;
        last = put(h, member(reduce(units(66'666'667), "last"), 1, no::Limit{100 + side * 5}));
        put(h, member(host_close(), 2));
    };
    run(host, tolerant(), {100, 100, 100, 100 + side * 5});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[2].handle() == last);
    near(fills[1].filled_working + fills[2].filled_working, units(66'666'667));
    CHECK(events<no::CancelledEvent>(host).empty() && events<no::MatchRejectedEvent>(host).empty());
}

// A claim of the rest counts so too. One is held, and two closes of 1.0 / 3 trade 33,333,333
// units each. The last close keeps 1 - 2.0 / 3 while 33,333,334 units are held, so 0.0000000067
// is free. "A fraction that does not buy one whole step is TermsUnresolved"
// (docs/pages/native-engine.md). The last close then takes all that is held.
void less_than_a_unit_free(double side) {
    Sizing host;
    host.close = 1.0 / 3;
    no::RequestHandle last, rest;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side));
        if (h.calculations != 2) return;
        last = put(h, member(reduce(1, "last"), 1, no::Limit{100 + side * 5}));
        for (int i = 0; i < 2; ++i) put(h, member(host_close(), 2));
        rest = put(h, {no::Reduce{no::ScopeFraction{1, no::ScopeClaim::NetOfSiblings}}, "rest", ""});
    };
    run(host, tolerant(), {100, 100, 100, 100 + side * 5});
    completed(host);
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(refused.size() == 1);
    CHECK(refused[0].handle() == rest && refused[0].reason == no::MatchRejectReason::TermsUnresolved);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4);
    CHECK(fills[3].handle() == last && fills[3].terminal);
    CHECK(events<no::CancelledEvent>(host).empty());
    near(host.physical_position().signed_units, 0);
}
} // namespace

int main() {
    for (const double side : {1.0, -1.0}) {
        const std::string way = side > 0 ? ", long" : ", short";
        const auto row = [&](const std::string& what, const auto& body) { test((what + way).c_str(), body); };
        row("a limit trades what the cut leaves", [&] { waiting_limit(side); });
        row("a close takes what the cut leaves", [&] { waiting_close(side); });
        row("two market orders at one opening", [&] { one_opening(side); });
        row("a size named at the match", [&] { at_the_match(side, 0.3, 0.27, 3'000'000); });
        // Past 2^53 units a double is no longer a whole count: the count of
        // 999,999,999.8 prints one last place above the difference.
        row("a size beyond 2^53 units", [&] {
            at_the_match(side, 1e9, 0.2, 99'999'999'980'000'000);
        });
        row("a cut that a size named at the match can't show", [&] { a_cut_unseen(side, false, false, 0); });
        row("a cut that a size named at once can't show", [&] { a_cut_unseen(side, false, true, 0); });
        row("a cut that the size of an order at once can't show", [&] { a_cut_unseen(side, true, true, 0); });
        row("a cut that the size of a turn can't show", [&] { a_cut_unseen(side, true, false, 2); });
        row("a cut that a book in a finer unit still counts", [&] { a_cut_in_a_finer_unit(side); });
        row("the group has taken all of it", [&] { used_up(side); });
        row("a rest that no order trades", [&] { rest_without_an_order(side); });
        const no::Trigger above = no::Limit{100 + side * 5}, below = no::Limit{100 - side * 5};
        for (const Spent& spent : {
                 Spent{"nothing left of a close", reduce(2.0 / 3, "last"), above, 2.0 / 3},
                 Spent{"nothing left of a close that has met no lot", reduce(2.0 / 3, "last"), above,
                       2.0 / 3, 1, true},
                 Spent{"nothing left of an entry", tx(2.0 / 3 * side, "last"), below, 2.0 / 3},
                 Spent{"nothing left of a size named at the match", host_size(side), no::Market{},
                       2.0 / 3, 1, true},
                 Spent{"nothing left after three closes", reduce(2.00000001, "last"), above, 2.0 / 3, 3},
                 Spent{"less than a unit left at a price", reduce(0.33333334, "last"), above, 1.0 / 3},
                 Spent{"less than a unit left at market", reduce(0.33333334, "last"), no::Market{},
                       1.0 / 3, 1, true}})
            row(spent.name, [&] { nothing_left(side, spent); });
        row("one unit left", [&] { a_unit_left(side, 0.66666666); });
        row("a third left", [&] { a_unit_left(side, 1.0 / 3); });
        row("less than a unit free for a claim of the rest", [&] { less_than_a_unit_free(side); });
    }
    std::printf("native group cut counts: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
