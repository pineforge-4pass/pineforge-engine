// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

#include <optional>
#include <string>

using namespace r4_test;

namespace {

enum class Market { Turn, Flat, Shrink };
enum class Size { Half, One, All };
enum class Price { Stop, Trail, StopLimit, Limit };

no::Request book_close(Size size, no::ScopeBasis basis = no::ScopeBasis::AtMatch) {
    if (size == Size::All) return flat();
    auto request = reduce(1);
    if (size == Size::Half) request.intent = no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::Gross, basis}};
    return request;
}

// Cancelling a spare bid restores the actual holding after a market order
// changed the projected book. The lot can then grant units to its exit.
void restore_holding(Host& host) {
    auto bid = tx(1, "spare");
    bid.trigger = no::Limit{50};
    REQUIRE(host.cancel(put(host, bid)).status == no::CancelStatus::Cancelled);
}

void check_turn(double side, Price price, Size size, Market market,
                no::ScopeBasis basis = no::ScopeBasis::AtMatch) {
    const bool shrink = market == Market::Shrink;
    const bool turn = market == Market::Turn;
    const double initial = shrink ? 5 : 1;
    const double next = 100 + (price == Price::Limit ? 2 : -2) * side;
    const bool fixed_limit = price == Price::Limit && size != Size::Half;
    Host host;
    no::RequestHandle opening, closing;
    bool working = false;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) opening = put(h, tx(side * initial, "lot"));
        if (h.calculations == 4) working = bool(h.native_working_request(closing));
        if (h.calculations != 2) return;
        REQUIRE(h.physical_position().signed_units == side * initial);
        put(h, tx(-side * (turn ? 2 : 1), "market"));

        if (!shrink && (price == Price::Trail || fixed_limit
                       || (price == Price::Stop && size != Size::Half))) {
            restore_holding(h);
        }

        auto request = book_close(size, basis);
        switch (price) {
        case Price::Stop: request.trigger = no::Stop{100 - side}; break;
        // "A trail counts from the first price after its call"
        // (docs/pages/native-engine.md): `next` starts it. Its seed is a best
        // price of 100, so `next` is past its stop already.
        case Price::Trail: request.trigger = no::Trail{1, next, {}, 100}; break;
        case Price::StopLimit: request.trigger = no::StopLimit{100 - side, next}; break;
        case Price::Limit:
            request.trigger = no::Limit{100 + side};
            // Fixed limits belong to the lot. The round selects a limit
            // only after the market order has had its turn.
            if (fixed_limit) request.owner = no::BindOpening{opening, h.cycle()};
            break;
        }
        closing = put(h, request);
    };
    auto setup = spec("close-after-turn");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, next, next});
    completed(host);
    REQUIRE(host.calculations == 4);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == (shrink ? 3u : 2u));
    CHECK(fills[0].handle() == opening && fills[0].resolved_price == 100);
    CHECK(fills[0].closed_units == 0 && fills[0].opened_units == side * initial);
    CHECK(fills[1].request().label == "market" && fills[1].resolved_price == next);
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == (turn ? -side : 0));
    CHECK(fills[1].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[1].interval_index() == fills[0].interval_index() + 1);

    if (shrink) {
        // A share with the default basis is taken of what is held at the
        // match: half of four is 2. AtAcceptance keeps half of five, 2.5.
        const double held = basis == no::ScopeBasis::AtMatch ? 4 : initial;
        const double units = size == Size::Half ? held / 2
                                                : size == Size::One ? 1 : 4;
        CHECK(fills[2].handle() == closing && fills[2].terminal);
        CHECK(fills[2].cursor.point.ordinal == fills[1].cursor.point.ordinal);
        CHECK(fills[2].resolved_price == next);
        CHECK(fills[2].closed_units == units && fills[2].opened_units == 0);
        CHECK(host.physical_position().signed_units == side * (4 - units));
        return;
    }
    CHECK(host.physical_position().signed_units == (turn ? -side : 0));
    if (price == Price::Stop || price == Price::Limit)
        CHECK(events<no::ActivatedEvent>(host).empty());
    const auto cancelled = events<no::CancelledEvent>(host);
    const auto empty = events<no::NoEffectEvent>(host);
    if (fixed_limit) {
        REQUIRE(!cancelled.empty());
        const auto& last = cancelled.back();
        CHECK(last.handle() == closing && last.reason == no::CancelReason::OwnerGone);
        CHECK(last.cause && last.cause->ordinal == fills[1].ordinal);
        CHECK(last.ordinal > fills[1].ordinal && empty.empty() && !working);
        return;
    }
    // "A close without an owner meets its lots at its first turn, at the first
    // price after its call, whether that price has reached it or not. That is its
    // own place: behind the orders sent before it, ahead of those sent behind it,
    // market or not. With nothing held at that turn it ends with `NoEffectEvent`,
    // whatever opens behind it." (docs/pages/native-engine.md)
    for (const auto& gone : cancelled) CHECK(gone.reason == no::CancelReason::User);
    const auto bound = events<no::CloseBoundEvent>(host);
    if (turn) {
        // expectation corrected: owner cancellation -> still working, because
        // the market order was sent first and leaves the other side.
        CHECK(working && empty.empty());
        REQUIRE(bound.size() == 1);
        CHECK(bound[0].definition->handle == closing && bound[0].ordinal > fills[1].ordinal);
        CHECK(bound[0].side == (side > 0 ? no::Side::Short : no::Side::Long));
    } else {
        // expectation corrected: owner cancellation -> no effect, because the
        // market order was sent first and leaves nothing. The close ends at its
        // turn in that round, once the program has heard of the fill.
        CHECK(!working && bound.empty());
        REQUIRE(empty.size() == 1);
        CHECK(empty[0].handle() == closing && empty[0].ordinal > fills[1].ordinal);
        CHECK(empty[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    }
}

// A stop-limit and a trail arm at their own turn, behind the first fill. Give each
// both openings so the loss of the first owner cannot cancel it before its turn.
struct TurnHost : Host {
    explicit TurnHost(Size size) : size(size) {}
    Size size;

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::BindCohort>(facts.definition->request.owner)) {
            const double held = facts.scope_exposure_units;
            terms.units = size == Size::Half ? held / 2 : size == Size::One ? 1 : held;
        }
        return terms;
    }
};

void check_open(double side, Size size, no::Trigger trigger) {
    const double next = 100 - side;
    const bool market = std::holds_alternative<no::Market>(trigger);
    const bool trail = std::holds_alternative<no::Trail>(trigger);
    const bool arms = trail || std::holds_alternative<no::StopLimit>(trigger);
    TurnHost host(size);
    no::CohortHandle cohort{};
    no::RequestHandle opening, reversal, closing;
    std::optional<NativeTrailState> left;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            opening = put(h, tx(side, "lot"));
            if (arms) {
                cohort = h.cohort_open();
                h.cohort_add(cohort, opening);
            }
        }
        if (h.calculations == 4) left = h.trail_state(closing);
        if (h.calculations != 2) return;
        REQUIRE(h.physical_position().signed_units == side);
        reversal = put(h, tx(-2 * side, "market"));
        auto request = book_close(size);
        if (arms) {
            h.cohort_add(cohort, reversal);
            request.owner = no::BindCohort{cohort};
            request.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt};
        }
        if (std::holds_alternative<no::Trail>(trigger)
            || (std::holds_alternative<no::Stop>(trigger) && size != Size::Half))
            restore_holding(h);
        request.trigger = trigger;
        closing = put(h, request);
    };
    auto setup = spec("close-at-open");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, next, next});
    completed(host);
    REQUIRE(host.calculations == 4);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // expectation corrected: 2 -> 3 fills for a stop, because it was sent after
    // the order that turns and covers the new lot, whose price reaches it here.
    // expectation corrected: 2 fills and no effect -> 3 fills for a stop-limit
    // on a roster that names both openings. "A close on a roster stands until it
    // has traded its units" (docs/pages/native-engine.md, "Cohorts"): behind the
    // turn its stop is met, and its limit closes the new lot.
    REQUIRE(fills.size() == (trail ? 2u : 3u));
    CHECK(fills[0].handle() == opening && fills[0].resolved_price == 100);
    CHECK(fills[0].opened_units == side && fills[0].closed_units == 0);
    CHECK(fills[1].handle() == reversal && fills[1].resolved_price == next);
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == -side);
    CHECK(fills[1].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[1].interval_index() == fills[0].interval_index() + 1);
    const auto empty = events<no::NoEffectEvent>(host);
    const auto bound = events<no::CloseBoundEvent>(host);
    if (!trail) {
        const double units = size == Size::Half ? 0.5 : 1;
        CHECK(empty.empty());
        CHECK(fills[2].handle() == closing && fills[2].terminal);
        CHECK(fills[2].cursor.point.ordinal == fills[1].cursor.point.ordinal);
        CHECK(fills[2].resolved_price == next);
        CHECK(fills[2].closed_units == units && fills[2].opened_units == 0);
        CHECK(host.physical_position().signed_units == -side * (1 - units));
        if (market) return;
        if (!arms) {
            // The stop's own place is behind the order that turns. It takes the
            // side of the position that order leaves.
            REQUIRE(bound.size() == 1);
            CHECK(bound[0].definition->handle == closing && bound[0].ordinal > fills[1].ordinal);
            CHECK(bound[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);
            CHECK(bound[0].side == (side > 0 ? no::Side::Short : no::Side::Long));
            return;
        }
    } else {
        CHECK(host.physical_position().signed_units == -side);
        // expectation corrected: no effect -> still working, because the roster
        // names the new lot too. "A close on a roster stands until it has traded
        // its units" (docs/pages/native-engine.md, "Cohorts"). The new lot is past
        // the trail's start, and `next` is its first price, so its best one. The
        // stop, one point behind it, stands at 100, and the price does not come
        // back there.
        CHECK(empty.empty());
        REQUIRE(left && left->activated);
        near(left->best_price, next);
        near(left->current_level, 100);
    }
    CHECK(bound.empty());
    const auto activated = events<no::ActivatedEvent>(host);
    REQUIRE(activated.size() == 1);
    // expectation corrected: before the turn -> behind it, because "in every round a
    // program's orders go one at a time: of those that can trade there, the one that
    // was sent first" (docs/pages/native-engine.md). A trail starts and a stop-limit
    // meets its stop at that turn of its own, and the turn at market was sent first.
    CHECK(activated[0].ordinal > fills[1].ordinal);
}

// A stop names two lots. The order at market that turns the position was sent behind it, and
// the opening where that one trades is past the stop's level already. "In every round a program's
// orders go one at a time: of those that can trade there, the one that was sent first, whatever
// its kind, its side and the distance of its price." (docs/pages/native-engine.md) So the stop
// goes first at that opening and closes both lots, 1 + 2 = 3. The turn finds nothing to close and
// opens all its 4 units. A turn that trades before the price is there ends the stop
// (test_native_named_lots_after_reversal.cpp).
void check_named_lots(double side) {
    const double past = 100 - 4 * side;
    Host host;
    no::RequestHandle first, second, stop, turn;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            first = put(h, tx(side, "first"));
            second = put(h, tx(2 * side, "second"));
        } else if (h.calculations == 2) {
            auto request = flat("stop");
            request.trigger = no::Stop{100 - 3 * side};
            request.owner = no::BindOpenings{{first, second}, h.cycle(), {}};
            stop = put(h, request);
        } else if (h.calculations == 3) {
            turn = put(h, tx(-4 * side, "turn"));
        }
    };
    auto setup = spec("named-lots-before-turn");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100, past, past});
    completed(host);
    REQUIRE(host.calculations == 5);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 4);
    CHECK(fills[0].handle() == first && fills[1].handle() == second);
    CHECK(fills[2].handle() == stop && fills[2].terminal && fills[2].resolved_price == past);
    CHECK(fills[2].closed_units == 3 && fills[2].opened_units == 0);
    CHECK(fills[2].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[2].interval_index() == fills[1].interval_index() + 2);
    CHECK(fills[3].handle() == turn && fills[3].resolved_price == past);
    CHECK(fills[3].closed_units == 0 && fills[3].opened_units == -4 * side);
    CHECK(fills[3].cursor.point.ordinal == fills[2].cursor.point.ordinal);
    CHECK(events<no::CancelledEvent>(host).empty() && events<no::NoEffectEvent>(host).empty());
    CHECK(host.native_working_requests().empty());
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots()[0].entry_incarnation == turn.incarnation);
    CHECK(host.physical_position().signed_units == -4 * side);
}

} // namespace

int main() {
    for (double side : {1., -1.})
        for (auto price : {Price::Stop, Price::Trail, Price::StopLimit, Price::Limit})
            for (auto size : {Size::Half, Size::One, Size::All})
                for (auto market : {Market::Turn, Market::Flat, Market::Shrink}) {
                    const std::string label = std::string(side > 0 ? "long " : "short ")
                        + (price == Price::Stop ? "stop " : price == Price::Trail ? "trail "
                           : price == Price::StopLimit ? "stop-limit " : "limit ")
                        + (size == Size::Half ? "half " : size == Size::One ? "one " : "all ")
                        + (market == Market::Turn ? "turn" : market == Market::Flat ? "flat" : "shrink");
                    test(label.c_str(), [=] { check_turn(side, price, size, market); });
                    if (size == Size::Half && market == Market::Shrink)
                        test((label + ", size from the call").c_str(), [=] {
                            check_turn(side, price, size, market, no::ScopeBasis::AtAcceptance);
                        });
                }
    for (double side : {1., -1.})
        for (auto size : {Size::Half, Size::One, Size::All}) {
            const std::string label = std::string(side > 0 ? "long " : "short ")
                + (size == Size::Half ? "half " : size == Size::One ? "one " : "all ");
            const double next = 100 - side;
            test((label + "stop at open").c_str(), [=] { check_open(side, size, no::Stop{next}); });
            test((label + "trail at open").c_str(), [=] { check_open(side, size, no::Trail{1, 100}); });
            test((label + "stop-limit at open").c_str(), [=] {
                check_open(side, size, no::StopLimit{next, next});
            });
            test((label + "market close").c_str(), [=] { check_open(side, size, no::Market{}); });
        }
    for (double side : {1., -1.}) {
        const std::string label = std::string(side > 0 ? "long " : "short ") + "stop for named lots at open";
        test(label.c_str(), [=] { check_named_lots(side); });
    }
    return failures != 0;
}
