// SPDX-License-Identifier: Apache-2.0
// A host can send an entry and a close at the same time and give the close
// no owner.
// The close has no side while nothing is held. The first lot gives it one at
// the print that opens the position, and from there the close belongs to that
// position. Every row runs as a long and as its mirror image.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

// The second bar moves from 100 to `end` in one stretch, the third on to `last`.
void one_stretch(Host& host, double end, double last) {
    auto setup = spec("close-waits-for-side");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    const auto add = [&](double open, double close) {
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + int64_t(bars.size()) * 60000});
    };
    add(100, 100);
    add(100, end);
    add(end, last);
    host.run(bars.data(), int(bars.size()));
    completed(host);
}

no::Request priced(no::Request request, no::Trigger trigger) {
    request.trigger = trigger;
    return request;
}

// Both orders name one cancel group. Each is a member of its own.
no::Request member(no::Request request, std::int64_t cohort) {
    request.group = no::Member{7, cohort, no::GroupEffect::Cancel};
    return request;
}

// One unit, half of what is held, or all of it.
struct Size { const char* name; no::Request request; double units; };
const Size sizes[] = {
    {"one ", reduce(1), 1},
    {"half ", {no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::Gross, no::ScopeBasis::AtMatch}}, "half", ""}, 0.5},
    {"all ", flat(), 1},
};

// The close's price lies ahead of the entry, at it, or behind it.
// Rule 16 of docs/order-machine.md: what is due at the price that opens a lot
// joins that round at once. Rule 13: a stop, and a limit the price stands
// beyond, are booked at the price of that point. So a close at the entry or
// behind it trades at the entry's own price.
// Distances count from 100 towards a gain. An entry below 100 is a limit.
struct Place { const char* name; double entry, exit, end; std::optional<double> stop, limit; };
const Place places[] = {
    {"stop", -2, -5, -6, -5, {}},
    {"limit", 2, 5, 6, {}, 5},
    {"stop-limit", -2, -5, -6, -5, -7},
    {"stop at the entry", 2, 2, 6, 2, {}},
    {"stop behind the entry", 2, 2, 6, 6, {}},
    {"limit behind the entry", 2, 2, 6, {}, 1},
    {"stop-limit behind the entry", 2, 2, 6, 6, 1},
};

// `side` is the side of the position, and all prices mirror around 100.
void check_pair(double side, const Place& place, const Size& size) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    const auto close = [&]() -> no::Trigger {
        if (!place.stop) return no::Limit{at(*place.limit)};
        if (!place.limit) return no::Stop{at(*place.stop)};
        return no::StopLimit{at(*place.stop), at(*place.limit)};
    };
    Host host;
    no::RequestHandle opening, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        opening = put(h, priced(tx(side), place.entry < 0 ? no::Trigger{no::Limit{at(place.entry)}}
                                                          : no::Trigger{no::Stop{at(place.entry)}}));
        closing = put(h, priced(size.request, close()));
    };
    one_stretch(host, at(place.end), at(place.end));
    CHECK(events<no::NoEffectEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == opening && fills[0].opened_units == side);
    near(fills[0].resolved_price, at(place.entry));
    CHECK(fills[1].handle() == closing && fills[1].opened_units == 0);
    near(fills[1].closed_units, size.units);
    near(fills[1].resolved_price, at(place.exit));
    CHECK(fills[1].interval_index() == fills[0].interval_index());
    near(host.physical_position().signed_units, side * (1 - size.units));
}

// A trailing close starts on the new lot and follows it into the next bar.
void check_trail(double side) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle opening, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        opening = put(h, priced(tx(side), no::Stop{at(2)}));
        closing = put(h, priced(reduce(1), no::Trail{1, at(4)}));
    };
    one_stretch(host, at(6), 100);
    CHECK(events<no::NoEffectEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == opening && fills[1].handle() == closing);
    near(fills[0].resolved_price, at(2));
    near(fills[1].resolved_price, at(5));
    near(host.physical_position().signed_units, 0);
}

// A target and a stop wait for one entry. The target ends the position on the
// same stretch. The stop belonged to that position, so it ends there too and
// doesn't wait for another one.
void check_two_closes(double side, const Size& size) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle opening, target, stop;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        opening = put(h, priced(tx(side), no::Stop{at(2)}));
        target = put(h, priced(flat(), no::Limit{at(4)}));
        stop = put(h, priced(size.request, no::Stop{at(-5)}));
    };
    one_stretch(host, at(6), at(-6));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == opening && fills[1].handle() == target);
    near(fills[0].resolved_price, at(2));
    near(fills[1].resolved_price, at(4));
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == stop && gone[0].reason == no::CancelReason::OwnerGone);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[1].ordinal);
    CHECK(events<no::NoEffectEvent>(host).empty());
    near(host.physical_position().signed_units, 0);
}

// The close trades in a cancel group with a second entry. Waiting for a side,
// and taking one, is no cancellation: the second entry keeps working.
void check_group(double side, const Size& size) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle first, second, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        first = put(h, priced(tx(side, "first"), no::Stop{at(2)}));
        second = put(h, member(priced(tx(side, "second"), no::Stop{at(4)}), 1));
        closing = put(h, member(priced(size.request, no::Stop{at(-5)}), 2));
    };
    one_stretch(host, at(3), at(6));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == first && fills[1].handle() == second);
    near(fills[0].resolved_price, at(2));
    near(fills[1].resolved_price, at(4));
    near(host.physical_position().signed_units, 2 * side);
    // The second entry traded, so its group ends the close, and only then.
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == closing && gone[0].ordinal > fills[1].ordinal);
    CHECK(events<no::NoEffectEvent>(host).empty());
}

// The entry that opens the position is in the close's own group. Its fill ends
// the close, which never gets to the price on the way back.
void check_entry_in_group(double side, const Size& size, no::Trigger trigger) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle opening, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        opening = put(h, member(priced(tx(side), no::Stop{at(2)}), 1));
        closing = put(h, member(priced(size.request, trigger), 2));
    };
    one_stretch(host, at(6), at(-8));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].handle() == opening);
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == closing);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[0].ordinal);
    CHECK(events<no::NoEffectEvent>(host).empty());
    near(host.physical_position().signed_units, side);
}

// Rule 14: at the entry's fill the close is on the opposite side. Its group
// cuts it to zero, even for two units or a size still to be bound. The trip
// back through the stop therefore leaves the entry's one unit in the book.
void check_reduce_group(double side, no::Request close) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle opening, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto entry = priced(tx(side), no::Stop{at(2)});
        entry.group = no::Member{7, 1, no::GroupEffect::Reduce};
        close.group = no::Member{7, 2, no::GroupEffect::Reduce};
        opening = put(h, entry);
        closing = put(h, priced(close, no::Stop{at(-5)}));
    };
    one_stretch(host, at(6), at(-8));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].handle() == opening && fills[0].opened_units == side);
    near(fills[0].resolved_price, at(2));
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == closing && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[0].ordinal);
    near(host.physical_position().signed_units, side);
}

// Rule 16 gives the stop to the first lot, even within a calculation. Rule
// 15 ends it on the immediate flatten, so crossing it cannot close lot two.
void check_immediate(double side) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle closing, first, flatten, second;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        closing = put(h, priced(reduce(1), no::Stop{at(-5)}));
        first = put(h, tx(side, "first"));
        apply(h, first);
        flatten = put(h, flat());
        apply(h, flatten);
        second = put(h, tx(side, "second"));
    };
    one_stretch(host, at(-8), at(-8));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].handle() == first && fills[1].handle() == flatten);
    CHECK(fills[2].handle() == second && fills[2].opened_units == side);
    CHECK(fills[2].interval_index() > fills[1].interval_index());
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == closing && gone[0].reason == no::CancelReason::OwnerGone);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[1].ordinal);
    near(host.physical_position().signed_units, side);
}

// Rule 16 puts the roster's limit to work at the opening print (distance 2).
// By rule 13 a limit at 1 already trades there; a limit at 5 trades at 5 on
// this same stretch, before the bar reaches 6.
void check_cohort(double side, double limit, double exit) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    struct RosterHost : Host {
        no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
                terms.units = facts.scope_exposure_units;
            return terms;
        }
    } host;
    no::RequestHandle opening, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto roster = h.cohort_open();
        opening = put(h, priced(tx(side), no::Stop{at(2)}));
        h.cohort_add(roster, opening);
        no::Request close{no::HostSized{no::HostSizedKind::Close, {}}, "close", ""};
        close.owner = no::BindCohort{roster};
        closing = put(h, priced(close, no::Limit{at(limit)}));
    };
    one_stretch(host, at(6), at(6));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == opening && fills[1].handle() == closing);
    CHECK(fills[1].interval_index() == fills[0].interval_index());
    near(fills[0].resolved_price, at(2));
    near(fills[1].resolved_price, at(exit));
    near(fills[1].closed_units, 1);
    near(host.physical_position().signed_units, 0);
}

// With nothing held and no entry on the way there is nothing to wait for.
void check_alone(double side) {
    Host host;
    no::RequestHandle closing;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) closing = put(h, priced(reduce(1), no::Stop{100 - 5 * side}));
    };
    one_stretch(host, 100, 100);
    const auto none = events<no::NoEffectEvent>(host);
    REQUIRE(none.size() == 1);
    CHECK(none[0].definition->handle == closing);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
}

} // namespace

int main() {
    for (double side : {1., -1.}) {
        const std::string label = side > 0 ? "long " : "short ";
        const no::Stop stop{100 - 5 * side};
        const no::StopLimit stop_limit{100 - 5 * side, 100 - 7 * side};
        for (const auto& size : sizes) {
            const auto name = label + size.name;
            for (const auto& place : places)
                test((name + place.name).c_str(), [&] { check_pair(side, place, size); });
            test((name + "behind a target").c_str(), [&] { check_two_closes(side, size); });
            test((name + "cancel group").c_str(), [&] { check_group(side, size); });
            test((name + "entry's group, stop").c_str(), [&] { check_entry_in_group(side, size, stop); });
            test((name + "entry's group, stop-limit").c_str(),
                 [&] { check_entry_in_group(side, size, stop_limit); });
        }
        test((label + "trail").c_str(), [&] { check_trail(side); });
        test((label + "close alone").c_str(), [&] { check_alone(side); });
        const Size group_sizes[] = {{"two ", reduce(2), 2}, sizes[1], sizes[2]};
        for (const auto& size : group_sizes)
            test((label + size.name + "reduce group").c_str(), [&] { check_reduce_group(side, size.request); });
        test((label + "immediate round trip").c_str(), [&] { check_immediate(side); });
        test((label + "cohort limit ahead").c_str(), [&] { check_cohort(side, 5, 5); });
        test((label + "cohort limit behind").c_str(), [&] { check_cohort(side, 1, 2); });
    }
    return failures != 0;
}
