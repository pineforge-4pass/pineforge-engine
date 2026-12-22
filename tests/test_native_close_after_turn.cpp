// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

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
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) opening = put(h, tx(side * initial, "lot"));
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
        case Price::Trail: request.trigger = no::Trail{1, 100}; break;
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
    // expectation corrected: empty turn -> owner cancellation, because
    // every resting price binds to the old position before collection.
    const auto cancelled = events<no::CancelledEvent>(host);
    REQUIRE(!cancelled.empty());
    const auto& last = cancelled.back();
    CHECK(last.handle() == closing && last.reason == no::CancelReason::OwnerGone);
    CHECK(last.cause && last.cause->ordinal == fills[1].ordinal);
    CHECK(last.ordinal > fills[1].ordinal && events<no::NoEffectEvent>(host).empty());
    if (price == Price::Stop || price == Price::Limit)
        CHECK(events<no::ActivatedEvent>(host).empty());
}

// Derived from the page, not measured: named lots stay the same lots. The
// turn closes both (1 + 2 - 4 = -1) and ends their stop, whether its level
// is passed at that very open or one bar later. The new lot stays.
void check_named_lots(double side, bool gap) {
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
    auto setup = spec("named-lots-after-turn");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100, gap ? past : 100, past});
    completed(host);
    REQUIRE(host.calculations == 5);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[2].handle() == turn && fills[2].resolved_price == (gap ? past : 100));
    CHECK(fills[2].closed_units == 3 && fills[2].opened_units == -side);
    const auto cancelled = events<no::CancelledEvent>(host);
    REQUIRE(cancelled.size() == 1);
    CHECK(cancelled[0].handle() == stop && cancelled[0].reason == no::CancelReason::OwnerGone);
    CHECK(cancelled[0].cause && cancelled[0].cause->ordinal == fills[2].ordinal);
    CHECK(events<no::NoEffectEvent>(host).empty() && host.native_working_requests().empty());
    REQUIRE(host.lots().size() == 1);
    CHECK(host.lots()[0].entry_incarnation == turn.incarnation);
    CHECK(host.physical_position().signed_units == -side);
}

// A trail or stop-limit arms before the first fill. Give it both openings
// so the loss of the first owner cannot cancel it before its turn.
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
    const bool arms = std::holds_alternative<no::Trail>(trigger)
        || std::holds_alternative<no::StopLimit>(trigger);
    TurnHost host(size);
    no::CohortHandle cohort{};
    no::RequestHandle opening, reversal, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            opening = put(h, tx(side, "lot"));
            if (arms) {
                cohort = h.cohort_open();
                h.cohort_add(cohort, opening);
            }
        }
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
    REQUIRE(fills.size() == (market ? 3u : 2u));
    CHECK(fills[0].handle() == opening && fills[0].resolved_price == 100);
    CHECK(fills[0].opened_units == side && fills[0].closed_units == 0);
    CHECK(fills[1].handle() == reversal && fills[1].resolved_price == next);
    CHECK(fills[1].closed_units == 1 && fills[1].opened_units == -side);
    CHECK(fills[1].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[1].interval_index() == fills[0].interval_index() + 1);
    const auto empty = events<no::NoEffectEvent>(host);
    if (market) {
        const double units = size == Size::Half ? 0.5 : 1;
        CHECK(empty.empty());
        CHECK(fills[2].handle() == closing && fills[2].terminal);
        CHECK(fills[2].cursor.point.ordinal == fills[1].cursor.point.ordinal);
        CHECK(fills[2].resolved_price == next);
        CHECK(fills[2].closed_units == units && fills[2].opened_units == 0);
        CHECK(host.physical_position().signed_units == -side * (1 - units));
        return;
    }
    CHECK(host.physical_position().signed_units == -side);
    // A cohort still owns the new lot but cannot change the collected
    // side. A stop bound to the old position expires with that position.
    const auto bound = events<no::CloseBoundEvent>(host);
    if (arms) {
        REQUIRE(empty.size() == 1);
        CHECK(empty[0].handle() == closing && empty[0].ordinal > fills[1].ordinal);
        CHECK(empty[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);
        CHECK(bound.empty());
    } else {
        // expectation corrected: 0 -> 1 binding, because the stop has a side before the turn.
        REQUIRE(bound.size() == 1);
        CHECK(bound[0].definition->handle == closing && bound[0].ordinal < fills[1].ordinal);
        CHECK(bound[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);
        CHECK(bound[0].side == (side > 0 ? no::Side::Long : no::Side::Short));
        CHECK(empty.empty());
        const auto cancelled = events<no::CancelledEvent>(host);
        REQUIRE(!cancelled.empty());
        const auto& last = cancelled.back();
        CHECK(last.handle() == closing && last.reason == no::CancelReason::OwnerGone);
        CHECK(last.cause && last.cause->ordinal == fills[1].ordinal);
    }
    const auto activated = events<no::ActivatedEvent>(host);
    REQUIRE(activated.size() == (arms ? 1u : 0u));
    if (arms) CHECK(activated[0].ordinal < fills[1].ordinal);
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
    for (double side : {1., -1.})
        for (bool gap : {false, true}) {
            const std::string label = std::string(side > 0 ? "long" : "short")
                + " stop for named lots, passed " + (gap ? "at" : "after") + " the turn";
            test(label.c_str(), [=] { check_named_lots(side, gap); });
        }
    return failures != 0;
}
