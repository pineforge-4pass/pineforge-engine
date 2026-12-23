// SPDX-License-Identifier: Apache-2.0
// A host can send a market entry and behind it a close at a price with no owner.
// The close has no side while nothing is held. "A close without an owner meets its
// lots at its first turn, at the first price after its call", and "With nothing held
// at that turn it ends with `NoEffectEvent`, whatever opens behind it"
// (docs/pages/native-engine.md). Its first turn is the next opening, behind the
// entry. The lot that the entry opens there gives it a side, and from there the
// close belongs to that position. Every row runs as a long and as its mirror image.
// expectation corrected: entries that wait at 2 or -2 -> entries at market, because
// a close no longer waits past its first turn for an order that opens.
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
// Distances count from 100, where the entry trades, towards a gain.
struct Place { const char* name; double exit, end; std::optional<double> stop, limit; };
const Place places[] = {
    {"stop", -5, -6, -5, {}},
    {"limit", 5, 6, {}, 5},
    {"stop-limit", -5, -6, -5, -7},
    {"stop at the entry", 0, 6, 0, {}},
    {"stop behind the entry", 0, 6, 4, {}},
    {"limit behind the entry", 0, 6, {}, -1},
    {"stop-limit behind the entry", 0, 6, 4, -1},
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
        opening = put(h, tx(side));
        closing = put(h, priced(size.request, close()));
    };
    one_stretch(host, at(place.end), at(place.end));
    CHECK(events<no::NoEffectEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == opening && fills[0].opened_units == side);
    near(fills[0].resolved_price, 100);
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
        opening = put(h, tx(side));
        closing = put(h, priced(reduce(1), no::Trail{1, at(4)}));
    };
    one_stretch(host, at(6), 100);
    CHECK(events<no::NoEffectEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == opening && fills[1].handle() == closing);
    near(fills[0].resolved_price, 100);
    near(fills[1].resolved_price, at(5));
    near(host.physical_position().signed_units, 0);
}

// A target and a stop are sent behind one entry. The target ends the position on
// the first stretch. The stop belonged to that position, so it ends there too and
// doesn't wait for another one.
void check_two_closes(double side, const Size& size) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle opening, target, stop;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        opening = put(h, tx(side));
        target = put(h, priced(flat(), no::Limit{at(4)}));
        stop = put(h, priced(size.request, no::Stop{at(-5)}));
    };
    one_stretch(host, at(6), at(-6));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == opening && fills[1].handle() == target);
    near(fills[0].resolved_price, 100);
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
        first = put(h, tx(side, "first"));
        second = put(h, member(priced(tx(side, "second"), no::Stop{at(4)}), 1));
        closing = put(h, member(priced(size.request, no::Stop{at(-5)}), 2));
    };
    one_stretch(host, at(3), at(6));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == first && fills[1].handle() == second);
    near(fills[0].resolved_price, 100);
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
// waiting close: a stop, a stop-limit, a limit the move goes through, and a
// trail that has not started, because a program declares its group itself.
void check_entry_in_group(double side, const Size& size, no::Trigger trigger) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle opening, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        opening = put(h, member(tx(side), 1));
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

// A call replaces another member of the close's group while the close still
// waits for its first turn. A replace names one order, so it never cancels the
// close, whether the entry moves or a market close takes its place. The close ends
// at that turn, for nothing is held.
// expectation corrected: the market close cancelled the waiting limit, 1 -> 0
// (docs/pages/native-engine.md, and 1.16.0).
// expectation corrected: replaced one calculation later -> in the same one, because
// the close waits for its first turn alone.
void check_replace_member(double side, no::Trigger trigger, bool moves) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle entry, closing;
    no::ReplaceStatus status = no::ReplaceStatus::InvalidHandle;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        entry = put(h, member(priced(tx(side, "second"), no::Stop{at(10)}), 1));
        closing = put(h, member(priced(reduce(1), trigger), 2));
        const no::Request next = moves ? member(priced(tx(side, "second"), no::Stop{at(11)}), 1)
                                       : flat("second");
        status = h.replace(entry, next).status;
    };
    one_stretch(host, 100, 100);
    CHECK(status == no::ReplaceStatus::Replaced);
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    for (const auto& event : events<no::CancelledEvent>(host)) CHECK(event.handle() != closing);
    const auto none = events<no::NoEffectEvent>(host);
    CHECK(std::count_if(none.begin(), none.end(),
                        [&](const no::NoEffectEvent& event) { return event.handle() == closing; }) == 1);
}

// "A fill in a reduce group takes its units off every other order of the group,
// whatever its side. An order for everything has no units to lose and stays"
// (docs/pages/native-engine.md). The entry buys one unit. A close of two has one
// left and sells it, and a close of everything sells what is held. Half of the
// one unit is less than the group has to take, so that close ends at its turn.
void check_reduce_group(double side, no::Request close, double sold) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    Host host;
    no::RequestHandle opening, closing;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto entry = tx(side);
        entry.group = no::Member{7, 1, no::GroupEffect::Reduce};
        close.group = no::Member{7, 2, no::GroupEffect::Reduce};
        opening = put(h, entry);
        closing = put(h, priced(close, no::Stop{at(-5)}));
    };
    one_stretch(host, at(6), at(-8));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto gone = events<no::CancelledEvent>(host);
    // expectation corrected: 1 -> 2 fills for two units and for everything,
    // because the entry's fill no longer ends the close, as in version 1.16.0
    // for two units.
    REQUIRE(fills.size() == (sold ? 2u : 1u));
    CHECK(fills[0].handle() == opening && fills[0].opened_units == side);
    near(fills[0].resolved_price, 100);
    near(host.physical_position().signed_units, side * (1 - sold));
    if (sold) {
        CHECK(gone.empty());
        CHECK(fills[1].handle() == closing && fills[1].closed_units == sold);
        near(fills[1].resolved_price, at(-5));
        return;
    }
    // expectation corrected: ended by the entry's fill -> by its own size,
    // because the cut of an open size waits until the size is known.
    const auto open = events<no::TermsResolvedEvent>(host);
    REQUIRE(open.size() == 1 && gone.size() == 1);
    CHECK(open[0].handle() == closing);
    near(open[0].pending_total, 1);
    near(open[0].effective_deduction, 0.5);
    CHECK(gone[0].handle() == closing && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == open[0].ordinal);
}

// "`execute_current` trades synchronously at the hook's quote, and is no turn of any
// other order" (docs/pages/native-engine.md). So the first lot comes and goes without
// the stop. Its first turn is the next opening, ahead of the second order, and
// nothing is held there. Crossing its price can't close lot two.
// expectation corrected: ended by the immediate flatten -> no effect at the next
// opening, because the stop met the first lot at once before. Version 1.16.0 does
// the same.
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
    const auto none = events<no::NoEffectEvent>(host);
    REQUIRE(none.size() == 1);
    CHECK(none[0].handle() == closing);
    CHECK(none[0].ordinal > fills[1].ordinal && none[0].ordinal < fills[2].ordinal);
    CHECK(events<no::CancelledEvent>(host).empty());
    near(host.physical_position().signed_units, side);
}

// The entry goes on a roster, and the close behind it is for all that the roster holds.
struct RosterHost : Host {
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = facts.scope_exposure_units;
        return terms;
    }

    void send(const no::Request& entry, no::Trigger price) {
        const auto roster = cohort_open();
        opening = put(*this, entry);
        cohort_add(roster, opening);
        no::Request close{no::HostSized{no::HostSizedKind::Close, {}}, "close", ""};
        close.owner = no::BindCohort{roster};
        closing = put(*this, priced(close, price));
    }

    no::RequestHandle opening, closing;
};

// Rule 16 puts the roster's limit to work at the opening print (distance 2).
// By rule 13 a limit at 1 already trades there; a limit at 5 trades at 5 on
// this same stretch, before the bar reaches 6.
void check_cohort(double side, double limit, double exit) {
    const auto at = [&](double distance) { return 100 + side * distance; };
    RosterHost host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) host.send(priced(tx(side), no::Stop{at(2)}), no::Limit{at(limit)});
    };
    one_stretch(host, at(6), at(6));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == host.opening && fills[1].handle() == host.closing);
    CHECK(fills[1].interval_index() == fills[0].interval_index());
    near(fills[0].resolved_price, at(2));
    near(fills[1].resolved_price, at(exit));
    near(fills[1].closed_units, 1);
    near(host.physical_position().signed_units, 0);
}

// A minute opens in which nobody trades: "market orders and limits can fill there,
// while a stop, a stop-limit and a trail wait for the next print"
// (docs/pages/native-engine.md). So the entry fills, and the stop on its roster has
// no turn. It stands without a side through the calculation that ends the minute.
// The next print is at its price, and there it closes the lot.
void check_quiet_opening(double side) {
    constexpr std::int64_t minute = 60000;
    const double level = 100 - 5 * side;
    RosterHost host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) return host.send(tx(side), no::Stop{level});
        CHECK(h.physical_position().signed_units == side);
        CHECK(h.native_working_request(host.closing));
    };
    auto setup = spec("close-waits-for-side");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar first{100, 100, 100, 100, 1, T};
    REQUIRE(host.stream_begin(&first, 1, "1", "1"));
    REQUIRE(host.stream_advance_time(T + 2 * minute));
    REQUIRE(host.stream_push_tick(TradeTick{T + 2 * minute + 1000, 1, level, 1}));
    REQUIRE(host.stream_end(false));
    completed(host);
    CHECK(host.calculations == 2);
    CHECK(events<no::NoEffectEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == host.opening && fills[1].handle() == host.closing);
    CHECK(fills[0].cursor.point.provenance == NativePriceProvenance::CarriedOpen);
    near(fills[0].resolved_price, 100);
    near(fills[1].resolved_price, level);
    near(fills[1].closed_units, 1);
    near(host.physical_position().signed_units, 0);
}

// Send c1 at the second open, before the fill there. "A market order sent from it
// takes part in that pass. An order at a price has its first turn behind it, where
// the bar's way begins, at the same price" (docs/pages/native-engine.md).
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

// c1 is sent before the fill of the two units and c2 from its notice. Both meet
// them where the bar's way begins. At their common level the older close goes first.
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

// The market orders that were sent with c1 have left nothing where its first turn
// comes, so it ends there without effect.
// expectation corrected: at the point of the opening -> at the one behind it, because
// an order at a price has its first turn behind the opening's round.
no::NoEffectEvent check_no_effect(const OpenHost& host, const no::ExecutionAppliedEvent& last) {
    const auto none = events<no::NoEffectEvent>(host);
    REQUIRE(none.size() == 1);
    CHECK(none[0].handle() == host.c1 && none[0].ordinal > last.ordinal);
    CHECK(none[0].cursor.point.ordinal > last.cursor.point.ordinal);
    CHECK(none[0].cursor.point.interval_index == last.cursor.point.interval_index);
    return none[0];
}

// c1 is sent before the order that turns the position. But its first turn comes
// behind the opening's round, so it works for the two new units as c2 does, which
// is sent from the turn's notice. At their common level the older close goes first.
template<class Price>
void check_turn(double side, Price level) {
    OpenHost host(-side, 2 * side, level);
    no::RequestHandle c2;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() == host.opening) c2 = put(h, priced(reduce(1, "c2"), level));
    };
    one_stretch(host, level.price, level.price);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // expectation corrected: 3 -> 4 fills, because c1 is not the old position's.
    REQUIRE(fills.size() == 4);
    CHECK(fills[1].handle() == host.opening && fills[1].closed_units == 1);
    CHECK(fills[1].opened_units == 2 * side);
    CHECK(events<no::CancelledEvent>(host).empty() && events<no::NoEffectEvent>(host).empty());
    CHECK(fills[2].handle() == host.c1 && fills[3].handle() == c2);
    for (std::size_t j = 2; j < fills.size(); ++j) {
        near(fills[j].resolved_price, level.price);
        near(fills[j].closed_units, 1);
    }
    near(host.physical_position().signed_units, 0);
}

// c1 still waits for its first turn when the notice of the opening comes, from flat
// and after a turn at market alike. The order that replaces it can close the new
// lot or add to it.
// expectation corrected: after a turn NotWorking -> as from flat, because a
// close without an owner meets its lots after the round's market orders.
// expectation corrected: ReplaceRejected -> Replaced for the order that adds,
// because "The successor can trade the other side" (docs/pages/native-engine.md).
void check_replace(double before, double side, double units) {
    OpenHost host(before, side, no::Limit{100 + 4 * side});
    no::ReplaceResult result;
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.handle() != host.opening) return;
        CHECK(fill.closed_units == std::abs(before) && fill.opened_units == side);
        result = h.replace(host.c1, priced(tx(units, "c1"), no::Limit{100 - 4 * units}));
    };
    one_stretch(host, 100, 100);
    CHECK(result.status == no::ReplaceStatus::Replaced && result.successor);
}

// The lot is opened and closed at one print by two market orders. Even a trip
// through c1's price leaves the next lot intact.
// expectation corrected: owner cancellation -> no effect, because c1 meets its
// lots after the round's market orders, and these have left none.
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
    check_no_effect(host, fills[1]);
    CHECK(events<no::CancelledEvent>(host).empty());
    CHECK(fills[2].handle() == next && fills[2].opened_units == -side);
    near(host.physical_position().signed_units, -side);
}

// The market order takes the held unit before c1 has met it. The waiting child
// loses its parent when c1 ends, not at the fill.
// expectation corrected: owner cancellation -> no effect for c1, because it
// meets its lots after the round's market orders, and this one has left none.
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
    const auto none = check_no_effect(host, fills[1]);
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == host.child && gone[0].reason == no::CancelReason::OwnerGone);
    CHECK(gone[0].cause && gone[0].cause->ordinal == none.ordinal);
    near(host.physical_position().signed_units, 0);
}

// An entry waits at 2, over two flat bars. The close doesn't wait for it: "With
// nothing held at that turn it ends with `NoEffectEvent`, whatever opens behind it"
// (docs/pages/native-engine.md). Its first turn is the first opening of the run.
// expectation corrected: the close trades at 4 -> it ends at the first opening and
// the unit stays, because it waited for the entry before.
void check_entry_that_waits(double side) {
    Host host;
    no::RequestHandle c1, entry;
    host.beginning = [&](Host& h) {
        c1 = put(h, priced(reduce(1, "c1"), no::Limit{100 + 4 * side}));
        entry = put(h, priced(tx(side), no::Stop{100 + 2 * side}));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        CHECK(!h.native_working_request(c1));
        CHECK(h.native_working_request(entry));
    };
    one_stretch(host, 100, 100 + 6 * side);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].handle() == entry && fills[0].opened_units == side);
    const auto none = events<no::NoEffectEvent>(host);
    REQUIRE(none.size() == 1);
    CHECK(none[0].handle() == c1 && none[0].cursor.point.interval_index == 0);
    near(host.physical_position().signed_units, side);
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
            // expectation corrected: the trail starts at 104 and sells at 105 -> the
            // entry's fill ends it, because "a completed leg ends its siblings"
            // (native_toolkit.hpp), started or not. Version 1.16.0 does the same.
            test((name + "entry's group, trail").c_str(), [&] { check_entry_in_group(side, size, trail); });
        }
        for (const bool moves : {false, true}) {
            const std::string replaced = label + (moves ? "entry moves, " : "entry becomes a close, ");
            test((replaced + "limit").c_str(), [&] { check_replace_member(side, limit, moves); });
            test((replaced + "trail").c_str(), [&] { check_replace_member(side, trail, moves); });
        }
        test((label + "trail").c_str(), [&] { check_trail(side); });
        test((label + "close alone").c_str(), [&] { check_alone(side); });
        // The units that each close still sells: 2 - 1, 0.5 - 1, and all of one.
        const Size group_sizes[] = {{"two ", reduce(2), 1}, {"half ", sizes[1].request, 0}, sizes[2]};
        for (const auto& size : group_sizes)
            test((label + size.name + "reduce group").c_str(),
                 [&] { check_reduce_group(side, size.request, size.units); });
        test((label + "immediate round trip").c_str(), [&] { check_immediate(side); });
        test((label + "cohort limit ahead").c_str(), [&] { check_cohort(side, 5, 5); });
        test((label + "cohort limit behind").c_str(), [&] { check_cohort(side, 1, 2); });
        test((label + "cohort stop, a minute without a trade").c_str(), [&] { check_quiet_opening(side); });
        test((label + "older limit first").c_str(), [&] { check_older_first(side, limit); });
        test((label + "older stop first").c_str(), [&] { check_older_first(side, stop); });
        test((label + "limit beside a turn at market").c_str(), [&] { check_turn(side, limit); });
        test((label + "stop beside a turn at market").c_str(), [&] { check_turn(side, stop); });
        test((label + "replace after turn, new side").c_str(), [&] { check_replace(-side, side, -side); });
        test((label + "replace after turn, old side").c_str(), [&] { check_replace(-side, side, side); });
        test((label + "replace on new close side").c_str(), [&] { check_replace(0, side, -side); });
        test((label + "replace on opposite side").c_str(), [&] { check_replace(0, side, side); });
        test((label + "opened and closed at one print").c_str(), [&] { check_round_trip(side); });
        test((label + "sent while held, closed at the same print").c_str(), [&] { check_held_close(side); });
        test((label + "an entry that waits for its price").c_str(), [&] { check_entry_that_waits(side); });
        test((label + "partial close").c_str(), [&] { check_partial(side); });
    }
    return failures != 0;
}
