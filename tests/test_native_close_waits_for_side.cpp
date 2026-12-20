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
// the close, which never gets to the price on the way back. The same for every
// waiting close that stands: a stop, a stop-limit and a limit the move goes through.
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

// A trail that has not started is no member of its group, so the entry's fill
// leaves it alone. It starts on the new lot and follows it, as in check_trail.
void check_trail_in_entry_group(double side, const Size& size) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle opening, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        opening = put(h, member(priced(tx(side), no::Stop{at(2)}), 1));
        closing = put(h, member(priced(size.request, no::Trail{1, at(4)}), 2));
    };
    one_stretch(host, at(6), at(-8));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == opening && fills[1].handle() == closing);
    near(fills[0].resolved_price, at(2));
    near(fills[1].resolved_price, at(5));
    near(fills[1].closed_units, size.units);
    for (const auto& event : events<no::CancelledEvent>(host)) CHECK(event.handle() != closing);
    CHECK(events<no::NoEffectEvent>(host).empty());
    near(host.physical_position().signed_units, side * (1 - size.units));
}

// A call replaces another member of the close's group while the close still
// waits for a side. An order of another kind with no units ends the group, and
// the waiting close with it. A replace with units and the same function, kind
// and group keeps the group, and the close keeps waiting. A trail that has not
// started is no member, so the end of the group leaves it alone.
void check_replace_member(double side, no::Trigger trigger, bool kept, bool stands) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle entry, closing;
    no::ReplaceStatus status = no::ReplaceStatus::InvalidHandle;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            entry = put(h, member(priced(tx(side, "second"), no::Stop{at(10)}), 1));
            closing = put(h, member(priced(reduce(1), trigger), 2));
        } else if (h.calculations == 2) {
            const no::Request next = kept ? member(priced(tx(side, "second"), no::Stop{at(11)}), 1)
                                          : flat("second");
            status = h.replace(entry, next).status;
        }
    };
    one_stretch(host, 100, 100);
    CHECK(status == no::ReplaceStatus::Replaced);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    std::size_t gone = 0;
    for (const auto& event : events<no::CancelledEvent>(host)) {
        if (event.handle() != closing) continue;
        ++gone;
        CHECK(event.reason == no::CancelReason::Group);
    }
    CHECK(gone == (kept || !stands ? 0u : 1u));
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
        const no::Limit limit{100 + 4 * side};
        const no::Trail trail{1, 100 + 4 * side};
        for (const auto& size : sizes) {
            const auto name = label + size.name;
            for (const auto& place : places)
                test((name + place.name).c_str(), [&] { check_pair(side, place, size); });
            test((name + "behind a target").c_str(), [&] { check_two_closes(side, size); });
            test((name + "cancel group").c_str(), [&] { check_group(side, size); });
            test((name + "entry's group, stop").c_str(), [&] { check_entry_in_group(side, size, stop); });
            test((name + "entry's group, stop-limit").c_str(),
                 [&] { check_entry_in_group(side, size, stop_limit); });
            test((name + "entry's group, limit").c_str(), [&] { check_entry_in_group(side, size, limit); });
            test((name + "entry's group, trail").c_str(), [&] { check_trail_in_entry_group(side, size); });
        }
        for (const bool kept : {false, true}) {
            const std::string replaced = label + (kept ? "kept replace, " : "replace ends the group, ");
            test((replaced + "limit").c_str(), [&] { check_replace_member(side, limit, kept, true); });
            test((replaced + "trail").c_str(), [&] { check_replace_member(side, trail, kept, false); });
        }
        test((label + "trail").c_str(), [&] { check_trail(side); });
        test((label + "close alone").c_str(), [&] { check_alone(side); });
    }
    return failures != 0;
}
