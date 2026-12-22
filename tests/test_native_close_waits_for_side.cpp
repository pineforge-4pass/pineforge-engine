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

// Send c1 at the second open, before the fill there. Its first chance to
// trade is the next price, even though the transaction can trade at once.
struct OpenHost : Host {
    OpenHost(double start, double end, no::Trigger price)
        : before(start), after(end), level(price) {
        calculation = [start](Host& h) {
            if (h.calculations == 1 && start != 0) apply(h, put(h, tx(start, "first")));
        };
    }

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        if (calculations != 1) return;
        CHECK(physical_position().signed_units == before);
        c1 = put(*this, priced(reduce(1, "c1"), level));
        opening = put(*this, tx(after - before));
    }

    double before, after;
    no::Trigger level;
    no::RequestHandle c1, opening;
};

// Rule 16 puts c1 to work on the two new units before the fill notice
// sends c2. At their common level rule 13 gives the older close first turn.
template<class Price>
void check_older_first(double side, Price level) {
    OpenHost host(0, 2 * side, level);
    no::RequestHandle c2;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == host.opening) c2 = put(h, priced(reduce(1, "c2"), level));
    };
    one_stretch(host, level.price, level.price);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fills.size() != 3) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 3 fills, got %zu\n", scenario, fills.size());
        ++failures;
        return;
    }
    CHECK(fills[0].handle() == host.opening && fills[0].opened_units == 2 * side);
    CHECK(fills[0].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[1].handle() == host.c1 && fills[2].handle() == c2);
    CHECK(fills[1].cursor.point.ordinal == fills[2].cursor.point.ordinal);
    for (std::size_t j = 1; j < fills.size(); ++j) {
        near(fills[j].resolved_price, level.price);
        near(fills[j].closed_units, 1);
    }
    near(host.physical_position().signed_units, 0);
}

// Rules 9 and 15: a price covering the whole position ends with the fill
// that takes its last lot, even before the price can trade.
void check_gone(const OpenHost& host, const no::ExecutionAppliedEvent& end) {
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == host.c1 && gone[0].reason == no::CancelReason::OwnerGone);
    CHECK(gone[0].cause && gone[0].cause->ordinal == end.ordinal);
    CHECK(events<no::NoEffectEvent>(host).empty());
}

// Rule 15 ends c1 on the turn. By rule 16 the two new units belong to a
// new position. Only c2, sent from the turn's notice, takes one of them.
template<class Price>
void check_turn(double side, Price level) {
    OpenHost host(-side, 2 * side, level);
    no::RequestHandle c2;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == host.opening) c2 = put(h, priced(reduce(1, "c2"), level));
    };
    one_stretch(host, level.price, level.price);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == host.opening && fills[1].closed_units == 1);
    CHECK(fills[1].opened_units == 2 * side);
    check_gone(host, fills[1]);
    CHECK(fills[2].handle() == c2 && fills[2].closed_units == 1);
    near(fills[2].resolved_price, level.price);
    near(host.physical_position().signed_units, side);
}

// Rule 15 leaves nothing to replace after a turn. From flat, rule 16
// gives c1 the new lot: only its closing side keeps the order's direction.
void check_replace(double before, double side, double units) {
    OpenHost host(before, side, no::Limit{100 + 4 * side});
    no::ReplaceResult result;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != host.opening) return;
        CHECK(fill.closed_units == std::abs(before) && fill.opened_units == side);
        result = h.replace(host.c1, priced(tx(units, "c1"), no::Limit{100 - 4 * units}));
    };
    one_stretch(host, 100, 100);
    if (before != 0) {
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2 && fills[1].handle() == host.opening);
        check_gone(host, fills[1]);
        CHECK(result.status == no::ReplaceStatus::NotWorking && !result.successor);
    } else if (units == -side) {
        CHECK(result.status == no::ReplaceStatus::Replaced && result.successor);
    } else {
        CHECK(result.status == no::ReplaceStatus::ReplaceRejected && !result.successor);
        CHECK(result.reason == no::RequestRejectReason::PlacementAdmission);
    }
}

// Rule 16 gives c1 the first lot. Rule 15 ends it on the very same
// print, so even a trip through its price leaves the next lot intact.
void check_round_trip(double side) {
    struct RoundTrip : OpenHost {
        using OpenHost::OpenHost;
        no::RequestHandle flatten;
        void on_native_bar_open(const Bar& bar, const NativeDecisionContext& at) override {
            OpenHost::on_native_bar_open(bar, at);
            if (calculations == 1) flatten = put(*this, flat());
        }
    } host(0, side, no::Limit{100 - 4 * side});
    no::RequestHandle next;
    host.calculation = [&](Host& h) {
        if (h.calculations != 2) return;
        CHECK(!h.native_working_request(host.c1));
        next = put(h, tx(-side, "next"));
    };
    one_stretch(host, 100, 100 - 6 * side);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].handle() == host.opening && fills[0].opened_units == side);
    CHECK(fills[1].handle() == host.flatten && fills[1].closed_units == 1);
    CHECK(fills[0].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    check_gone(host, fills[1]);
    CHECK(fills[2].handle() == next && fills[2].opened_units == -side);
    near(host.physical_position().signed_units, -side);
}

// Rules 9 and 15: the close already covers the held lot. When the
// opening print takes the last unit, the close goes with it. Its waiting
// child loses its parent at the cancellation, not at the original fill.
void check_held_close(double side) {
    struct Held : OpenHost {
        using OpenHost::OpenHost;
        no::RequestHandle child;
        void on_native_bar_open(const Bar& bar, const NativeDecisionContext& at) override {
            OpenHost::on_native_bar_open(bar, at);
            if (calculations != 1) return;
            auto request = priced(reduce(1, "child"), level);
            request.owner = no::WaitForApplied{c1};
            child = put(*this, request);
        }
    } host(side, 0, no::Stop{100 - 4 * side});
    one_stretch(host, 100, 100);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == host.opening && fills[1].closed_units == 1);
    CHECK(fills[1].cursor.point.path_phase == NativePathPhase::Open);
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 2);
    CHECK(gone[0].handle() == host.c1 && gone[0].reason == no::CancelReason::OwnerGone);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[1].ordinal);
    CHECK(gone[1].handle() == host.child && gone[1].reason == no::CancelReason::OwnerGone);
    CHECK(gone[1].cause && gone[1].cause->ordinal == gone[0].ordinal);
    near(host.physical_position().signed_units, 0);
}

// Rule 9 keeps the close waiting for the pending entry over two flat
// bars. Rule 16 gives it that first lot, which it closes at its limit.
void check_wait_for_first(double side) {
    Host host;
    no::RequestHandle c1, entry;
    host.beginning = [&](Host& h) {
        c1 = put(h, priced(reduce(1, "c1"), no::Limit{100 + 4 * side}));
        entry = put(h, priced(tx(side), no::Stop{100 + 2 * side}));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations <= 2) {
            CHECK(h.physical_position().signed_units == 0);
            CHECK(h.native_working_request(c1));
        }
    };
    one_stretch(host, 100, 100 + 6 * side);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == entry && fills[0].opened_units == side);
    CHECK(fills[1].handle() == c1 && fills[1].closed_units == 1);
    near(fills[1].resolved_price, 100 + 4 * side);
    near(host.physical_position().signed_units, 0);
}

// Rule 15 leaves the position alive after one of two units goes.
// Rule 9 keeps c1 on the remaining unit until its price is reached.
void check_partial(double side) {
    OpenHost host(2 * side, side, no::Limit{100 + 4 * side});
    one_stretch(host, 100 + 6 * side, 100 + 6 * side);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].handle() == host.opening && fills[1].closed_units == 1);
    CHECK(fills[2].handle() == host.c1 && fills[2].closed_units == 1);
    near(fills[2].resolved_price, 100 + 4 * side);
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
        const Size group_sizes[] = {{"two ", reduce(2), 2}, sizes[1], sizes[2]};
        for (const auto& size : group_sizes)
            test((label + size.name + "reduce group").c_str(), [&] { check_reduce_group(side, size.request); });
        test((label + "immediate round trip").c_str(), [&] { check_immediate(side); });
        test((label + "cohort limit ahead").c_str(), [&] { check_cohort(side, 5, 5); });
        test((label + "cohort limit behind").c_str(), [&] { check_cohort(side, 1, 2); });
        test((label + "older limit first").c_str(), [&] { check_older_first(side, limit); });
        test((label + "older stop first").c_str(), [&] { check_older_first(side, stop); });
        test((label + "limit ends at turn").c_str(), [&] { check_turn(side, limit); });
        test((label + "stop ends at turn").c_str(), [&] { check_turn(side, stop); });
        test((label + "replace after turn, new side").c_str(), [&] { check_replace(-side, side, -side); });
        test((label + "replace after turn, old side").c_str(), [&] { check_replace(-side, side, side); });
        test((label + "replace on new close side").c_str(), [&] { check_replace(0, side, -side); });
        test((label + "replace on opposite side").c_str(), [&] { check_replace(0, side, side); });
        test((label + "opened and closed at one print").c_str(), [&] { check_round_trip(side); });
        test((label + "sent while held, closed at the same print").c_str(), [&] { check_held_close(side); });
        test((label + "waits for the first position").c_str(), [&] { check_wait_for_first(side); });
        test((label + "partial close").c_str(), [&] { check_partial(side); });
    }
    return failures != 0;
}
