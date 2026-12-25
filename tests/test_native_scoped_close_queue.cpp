// SPDX-License-Identifier: Apache-2.0
// A native close at a stop, a limit, a stop-limit or a trail is one order in the
// queue with a scope: everything, one opening, or a roster of openings. It keeps
// the place of its call. At its turn it takes what is held of its scope, at most
// its own units.
//
// Every row runs as a long and as its mirror image about 100.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace r4_test;

NativeRunSpec settings(const char* key) {
    auto setup = spec(key);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

std::vector<no::ExecutionAppliedEvent> fills_of(const Host& host, std::size_t expected) {
    completed(host);
    auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fills.size() != expected)
        std::printf("  %s: %zu fills, expected %zu\n", scenario, fills.size(), expected);
    REQUIRE(fills.size() == expected);
    return fills;
}

void check_close(const no::ExecutionAppliedEvent& fill, const no::RequestHandle& order,
                 double units, double price) {
    if (fill.handle() != order)
        std::printf("  %s: \"%s\" traded\n", scenario, fill.request().label.c_str());
    CHECK(fill.handle() == order && fill.terminal);
    CHECK(fill.closed_units == units && fill.opened_units == 0);
    CHECK(fill.resolved_price == price);
}

// The one request that ended without a trade: a fill of its group ended it.
void check_ended_by_group(const Host& host, const no::RequestHandle& order,
                          const no::ExecutionAppliedEvent& fill) {
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == order && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fill.ordinal);
}

// A leg that waits for its entry and then closes everything the entry opened.
no::Request leg(const char* label, no::Trigger trigger, const no::RequestHandle& entry,
                std::int64_t member, no::GroupEffect effect = no::GroupEffect::Cancel) {
    no::Request request{no::Reduce{no::OwnerOpenedUnits{}}, label, ""};
    request.trigger = std::move(trigger);
    request.owner = no::WaitForApplied{entry};
    request.group = no::Member{1, member, effect};
    return request;
}

// Two limits stand at 110 over ten units. The older one closes all of its
// opening, the younger one six. A market order takes four in between. Limits at
// one price trade in the order of the queue (docs/order-machine.md, "A round of
// fills"), and a cut sends nobody to its back: the older limit sells the
// 10 - 4 = 6 left, and the younger one finds nothing.
void place_kept_through_a_cut(double side) {
    Host host;
    no::RequestHandle entry, older;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            entry = put(h, tx(10 * side, "entry"));
        } else if (h.calculations == 2) {
            auto bound = flat("older");
            bound.trigger = no::Limit{100 + 10 * side};
            bound.owner = no::BindOpening{entry, h.cycle()};
            older = put(h, bound);
            auto younger = reduce(6, "younger");
            younger.trigger = no::Limit{100 + 10 * side};
            put(h, younger);
            put(h, reduce(4, "cut"));
        }
    };
    run(host, settings("place-kept"), {100, 100, 100, 100 + 10 * side});
    const auto fills = fills_of(host, 3);
    CHECK(fills[1].request().label == "cut" && fills[1].closed_units == 4);
    check_close(fills[2], older, 6, 100 + 10 * side);
    CHECK(host.physical_position().signed_units == 0);
}

// Two protective legs of one bracket stand three and five points behind the
// opening at 100, and the open jumps over both to 90. Each leg is an order of
// its own, so "the one that was sent first, whatever its kind, its side and the
// distance of its price" (docs/pages/native-engine.md) has the first turn, and
// its fill ends the other. The nearer leg is a second stop, or a trail that
// stays three points behind the best price, here the opening itself.
void older_leg_first(double side, bool trail) {
    Host host;
    no::RequestHandle nearer, farther;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto entry = put(h, tx(2 * side, "entry"));
        no::Trigger behind = no::Stop{100 - 3 * side};
        if (trail) behind = no::Trail{3, std::nullopt};
        nearer = put(h, leg("nearer", behind, entry, 1));
        farther = put(h, leg("farther", no::Stop{100 - 5 * side}, entry, 2));
    };
    run(host, settings("older-leg-first"), {100, 100, 100 - 10 * side});
    const auto fills = fills_of(host, 2);
    // expectation corrected: the farther leg sold and the nearer one ended ->
    // the other way round, because the nearer one was sent first, as in version
    // 1.16.0.
    check_close(fills[1], nearer, 2, 100 - 10 * side);
    check_ended_by_group(host, farther, fills[1]);
}

// Ten units at 100, a target for all at 110 and a stop-limit for all with its
// stop at 95 and its limit at 96. Both legs stand in the queue, none on the
// lot. At 95 the stop is reached and the limit is not. At 96 the ten units go,
// and the group ends the target.
void bracket_with_stop_limit(double side, no::GroupEffect effect) {
    Host host;
    no::RequestHandle target, guard;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            const auto entry = put(h, tx(10 * side, "entry"));
            target = put(h, leg("target", no::Limit{100 + 10 * side}, entry, 1, effect));
            guard = put(h, leg("guard", no::StopLimit{100 - 5 * side, 100 - 4 * side}, entry, 2, effect));
        } else if (h.calculations == 2) {
            const auto* book = NativeExecutionConsumer::settlement_book(h);
            REQUIRE(book && book->state().lots.size() == 1);
            CHECK(book->state().orders.size() == 2);
        }
    };
    run(host, settings("bracket-with-stop-limit"), {100, 100, 100 - 5 * side, 100 - 4 * side});
    const auto fills = fills_of(host, 2);
    check_close(fills[1], guard, 10, 100 - 4 * side);
    const auto armed = events<no::ActivatedEvent>(host);
    REQUIRE(armed.size() == 1);
    CHECK(armed[0].definition->handle == guard && armed[0].reached_price == 100 - 5 * side);
    CHECK(armed[0].cursor.point.interval_index == fills[1].interval_index() - 1);
    check_ended_by_group(host, target, fills[1]);
    CHECK(host.physical_position().signed_units == 0);
}

// A share with the default basis is taken of what its opening still holds at
// the match (native_order.hpp, ScopeBasis). Ten units, four sold by another
// order, then half: (10 - 4) / 2 = 3.
void share_after_a_cut(double side) {
    Host host;
    no::RequestHandle half, guard;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            const auto entry = put(h, tx(10 * side, "entry"));
            auto request = leg("half", no::Limit{100 + 10 * side}, entry, 1);
            request.intent = no::Reduce{no::ScopeFraction{0.5}};
            half = put(h, request);
            guard = put(h, leg("guard", no::Stop{100 - 10 * side}, entry, 2));
        } else if (h.calculations == 2) {
            put(h, reduce(4, "cut"));
        }
    };
    run(host, settings("share-after-a-cut"), {100, 100, 100, 100 + 10 * side});
    const auto fills = fills_of(host, 3);
    CHECK(fills[1].request().label == "cut" && fills[1].closed_units == 4);
    check_close(fills[2], half, 3, 100 + 10 * side);
    check_ended_by_group(host, guard, fills[2]);
    CHECK(host.physical_position().signed_units == 3 * side);
}

enum class Beside { Stop, StopLimit, Unowned };

// A program declares its group itself, so a trail is a member before it has
// started: "a completed leg ends its siblings" (native_toolkit.hpp). Ten units
// at 100, a close of four and a trail of four in one group. The close trades
// first. Then the price passes the trail's start at 106 and falls back by more
// than its two points, but the trail has gone: 10 - 4 = 6 stay. The close is a
// leg with a stop at 95, a leg with a stop at 95 and a limit at 96, or a limit
// at 104 on the whole position. Version 1.16.0 does the same.
void trail_ends_before_its_start(double side, Beside beside, no::GroupEffect effect) {
    Host host;
    no::RequestHandle close, trail;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto entry = put(h, tx(10 * side, "entry"));
        const auto four = [&](const char* label, no::Trigger trigger, std::int64_t member) {
            auto request = leg(label, std::move(trigger), entry, member, effect);
            request.intent = no::Reduce{no::ExplicitUnits{4}};
            if (beside == Beside::Unowned) request.owner = no::Independent{};
            return put(h, request);
        };
        no::Trigger price = no::Limit{at(4)};
        if (beside == Beside::Stop) price = no::Stop{at(-5)};
        if (beside == Beside::StopLimit) price = no::StopLimit{at(-5), at(-4)};
        close = four("close", price, 1);
        trail = four("trail", no::Trail{2, at(6)}, 2);
    };
    const auto setup = settings("trail-before-its-start");
    if (beside == Beside::Stop) run(host, setup, {100, 100, at(-5), at(8), 100});
    if (beside == Beside::StopLimit) run(host, setup, {100, 100, at(-5), at(-4), at(8), 100});
    if (beside == Beside::Unowned) run(host, setup, {100, 100, at(4), at(8), 100});
    const auto fills = fills_of(host, 2);
    check_close(fills[1], close, 4, at(beside == Beside::Stop ? -5 : beside == Beside::StopLimit ? -4 : 4));
    check_ended_by_group(host, trail, fills[1]);
    CHECK(host.physical_position().signed_units == 6 * side);
}

// The host asks for everything its roster holds at the match.
struct Roster : Host {
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
};

no::Request roster_close(no::CohortHandle roster, no::Trigger trigger) {
    no::Request request{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "close", ""};
    request.trigger = std::move(trigger);
    request.owner = no::BindCohort{roster};
    return request;
}

// The close stands in the queue from its call on, also while its roster holds
// nothing, so at 110 it comes before the limit that was sent behind it. It sells
// the member's one unit, bought at 95, and the younger limit finds 3 - 1 = 2
// units of the three it asks for. The roster holds no lot when the close is
// sent, or one that leaves before the member comes.
void roster_close_keeps_its_place(double side, bool emptied) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle first, close, younger;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(2 * side, "outside"));
            roster = h.cohort_open();
            if (emptied) {
                first = put(h, tx(side, "first"));
                h.cohort_add(roster, first);
            }
        } else if (h.calculations == 2) {
            auto member = tx(side, "member");
            member.trigger = no::Limit{100 - 5 * side};
            h.cohort_add(roster, put(h, member));
            close = put(h, roster_close(roster, no::Limit{100 + 10 * side}));
            auto request = reduce(3, "younger");
            request.trigger = no::Limit{100 + 10 * side};
            younger = put(h, request);
            if (emptied) {
                auto leave = flat("leave");
                leave.owner = no::BindOpening{first, h.cycle()};
                put(h, leave);
            }
        }
    };
    run(host, settings("roster-keeps-its-place"), {100, 100, 100, 100 - 5 * side, 100 + 10 * side});
    const auto fills = fills_of(host, emptied ? 6 : 4);
    check_close(fills[fills.size() - 2], close, 1, 100 + 10 * side);
    check_close(fills.back(), younger, 2, 100 + 10 * side);
    CHECK(host.physical_position().signed_units == 0);
}

enum class Next { Waits, Cancelled, Later, AtOnce, AfterStop };

// A roster names A, which is held when the stop at 97 is sent and then leaves by
// an order of its own. "A close on a roster stands until it has traded its
// units, its group has ended it, or the program ends it, also while nothing of
// the roster is held: the program can add an opening at any time"
// (docs/pages/native-engine.md, "Cohorts"). A lot C that is not on the roster is
// held beside it, or nothing is held at all.
//   Waits:     B stands on the roster too and buys at 102. The stop sells it.
//   Cancelled: B stands there and is cancelled once A has left. The stop still
//              waits two bars later, until the program cancels it.
//   Later:     B is sent and added a bar after A has left. The stop sells it.
//   AtOnce:    the same, but the program trades B in the call that has sent it.
//   AfterStop: as Later, but A leaves by an older stop at the same price.
void roster_close_waits_for_the_next(double side, bool beside, Next next) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, b, close;
    const auto at = [side](double distance) { return 100 + distance * side; };
    const bool stands = next == Next::Waits || next == Next::Cancelled;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            a = put(h, tx(side, "A"));
            if (beside) put(h, tx(side, "C"));
            roster = h.cohort_open();
            h.cohort_add(roster, a);
            if (stands) {
                auto later = tx(side, "B");
                later.trigger = no::Stop{at(2)};
                b = put(h, later);
                h.cohort_add(roster, b);
            }
        } else if (h.calculations == 2) {
            auto leave = flat("leave");
            leave.owner = no::BindOpening{a, h.cycle()};
            if (next == Next::AfterStop) leave.trigger = no::Stop{at(-3)};
            put(h, leave);
            close = put(h, roster_close(roster, no::Stop{at(-3)}));
        } else if (h.calculations == 3) {
            CHECK(h.physical_position().signed_units == (beside ? side : 0));
            CHECK(h.native_working_request(close).has_value());
            if (next == Next::Cancelled) CHECK(h.cancel(b).status == no::CancelStatus::Cancelled);
        } else if (h.calculations == 4 && !stands) {
            b = put(h, tx(side, "B"));
            h.cohort_add(roster, b);
            if (next == Next::AtOnce) apply(h, b);
        } else if (h.calculations == 5 && next == Next::Cancelled) {
            CHECK(h.cancel(close).status == no::CancelStatus::Cancelled);
        }
    };
    const auto setup = settings("roster-waits-for-the-next");
    if (stands) run(host, setup, {100, 100, 100, at(2), at(-3)});
    else run(host, setup, {100, 100, next == Next::AfterStop ? at(-3) : at(0), 100, 100, at(-3)});
    const bool sold = next != Next::Cancelled;
    const auto fills = fills_of(host, (beside ? 3 : 2) + (sold ? 2 : 0));
    CHECK(events<no::NoEffectEvent>(host).empty());
    if (sold) {
        CHECK(fills[fills.size() - 2].handle() == b);
        check_close(fills.back(), close, 1, at(-3));
    }
    CHECK(host.physical_position().signed_units == (beside ? side : 0));
}

enum class Loss { Left, Removed, Withdrawn, Turned };

// A roster's stop-limit has met its stop at 97 with A held, and its limit at 99
// works when the roster loses A. The close keeps what it has reached: it trades
// the roster's next lot, B, at the limit without meeting the stop again.
//   Left:      an order of its own sells A at 97. B buys at 98.
//   Removed:   the program takes A off the roster and A stays held. The price
//              reaches 99 with nothing of the roster held. B buys at 98.
//   Withdrawn: the same, but A was replaced before it filled. The program takes
//              it off by its first handle, which names the same member
//              (docs/pages/native-engine.md, "Cohorts").
//   Turned:    an order that is not on the roster turns the position at 97. B
//              sells at 101 and is bought back at 99. Version 1.16.0's stop-limit
//              works on after a turn too.
void met_stop_limit_takes_the_next(double side, Loss loss) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, b, close;
    const bool removed = loss == Loss::Removed || loss == Loss::Withdrawn;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            auto opening = tx(side, "A");
            if (loss == Loss::Withdrawn) opening.trigger = no::Limit{at(-50)};
            a = put(h, opening);
            roster = h.cohort_open();
            h.cohort_add(roster, a);
            if (loss != Loss::Withdrawn) return;
            const auto result = h.replace(a, tx(side, "A"));
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            CHECK(*result.successor != a);
        } else if (h.calculations == 2) {
            close = put(h, roster_close(roster, no::StopLimit{at(-3), at(-1)}));
        } else if (h.calculations == 3) {
            auto later = tx(loss == Loss::Turned ? -side : side, "B");
            if (loss == Loss::Left) {
                auto leave = flat("leave");
                leave.owner = no::BindOpening{a, h.cycle()};
                put(h, leave);
                later.trigger = no::Stop{at(-2)};
            } else if (removed) {
                h.cohort_remove(roster, a);
                later.trigger = no::Limit{at(-2)};
            } else {
                put(h, tx(-2 * side, "turn"));
                later.trigger = no::Limit{at(1)};
            }
            b = put(h, later);
            h.cohort_add(roster, b);
        }
    };
    run(host, settings("met-stop-limit"),
        {100, 100, at(-3), at(removed ? -1 : -3), at(loss == Loss::Turned ? 1 : -2), at(-1)});
    const auto fills = fills_of(host, removed ? 3 : 4);
    CHECK(fills[fills.size() - 2].handle() == b);
    check_close(fills.back(), close, 1, at(-1));
    // B can be a stop with an activation of its own.
    int met = 0;
    for (const auto& event : events<no::ActivatedEvent>(host)) {
        if (event.definition->handle != close) continue;
        ++met;
        CHECK(event.reached_price == at(-3));
    }
    CHECK(met == 1);
    CHECK(events<no::NoEffectEvent>(host).empty());
    CHECK(host.physical_position().signed_units == (loss == Loss::Left ? 0 : removed ? side : -side));
}

// A has left when C buys at 95. C is in the close's cancel group, so its fill
// ends the close, which still waits with nothing of its roster held: a stop, or
// a market order whose own batch has sold A before its turn.
void group_ends_a_waiting_roster_close(double side, bool at_market) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, close;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            a = put(h, tx(side, "A"));
            roster = h.cohort_open();
            h.cohort_add(roster, a);
        } else if (h.calculations == 2) {
            auto leave = flat("leave");
            leave.owner = no::BindOpening{a, h.cycle()};
            auto waits = roster_close(roster, no::Stop{100 - 3 * side});
            if (at_market) {
                waits.trigger = no::Market{};
                leave.batch = waits.batch = 1;
            }
            waits.group = no::Member{1, 1, no::GroupEffect::Cancel};
            put(h, leave);
            close = put(h, waits);
            auto peer = tx(side, "C");
            peer.trigger = no::Limit{100 - 5 * side};
            peer.group = no::Member{1, 2, no::GroupEffect::Cancel};
            put(h, peer);
        }
    };
    run(host, settings("group-ends-a-roster-close"), {100, 100, 100, 100 - 5 * side});
    const auto fills = fills_of(host, 3);
    CHECK(fills[2].request().label == "C");
    check_ended_by_group(host, close, fills[2]);
    CHECK(host.physical_position().signed_units == side);
}

// At market a roster's close waits for its lot too, and "a market order trades
// at an opening" (docs/pages/native-engine.md). A buys at 95 on the way from 100
// to 94. The close doesn't trade in that bar, which ends at 98. It sells at 97,
// where the next bar opens.
void market_close_of_a_roster_waits_for_the_open(double side) {
    Roster host;
    no::RequestHandle member, close;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto roster = h.cohort_open();
        auto request = tx(side, "A");
        request.trigger = no::Limit{at(-5)};
        member = put(h, request);
        h.cohort_add(roster, member);
        close = put(h, roster_close(roster, no::Market{}));
    };
    REQUIRE(host.configure_native(settings("roster-at-market")).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, T},
                        {100, std::max(at(0), at(-6)), std::min(at(0), at(-6)), at(-2), 1, T + 60000},
                        {at(-3), at(-3), at(-3), at(-3), 1, T + 120000}};
    host.run(bars, 3);
    const auto fills = fills_of(host, 2);
    CHECK(fills[0].handle() == member && fills[0].interval_index() == 1);
    CHECK(fills[0].resolved_price == at(-5));
    check_close(fills[1], close, 1, at(-3));
    CHECK(fills[1].interval_index() == 2);
    CHECK(host.physical_position().signed_units == 0);
}

// A bar in points from 100, counted in favour of the position.
struct Row {
    double open, best, worst, close;
};

// The price rises to 112 and comes back to 108, rests there and falls to 90.
constexpr Row still{0, 0, 0, 0}, rise{0, 12, 0, 8}, rest{8, 8.5, 7.5, 8}, fall{8, 8.2, -10, -10},
    low{-10, -10, -10, -10};

void run_rows(Host& host, const NativeRunSpec& setup, double side, const std::vector<Row>& rows) {
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const auto at = [side](double distance) { return 100 + distance * side; };
    std::vector<Bar> bars;
    for (const auto& row : rows)
        bars.push_back({at(row.open), std::max(at(row.best), at(row.worst)),
                        std::min(at(row.best), at(row.worst)), at(row.close), 1,
                        T + std::int64_t(bars.size()) * 60000});
    host.run(bars.data(), int(bars.size()));
}

void run_rows(Host& host, const char* key, double side, const std::vector<Row>& rows) {
    run_rows(host, settings(key), side, rows);
}

no::Request leave_of(const no::RequestHandle& opening, const Host& host) {
    auto request = flat("leave");
    request.owner = no::BindOpening{opening, host.cycle()};
    return request;
}

// A roster's close at market finds nothing when A has left at 100 by an order
// sent before it. It stands ("Cohorts", as above). B buys at 95 on the way to
// 94, and the close sells it at 97, where the next bar opens: at market it waits
// for an opening there too. The order that sells A and the close are a batch
// each, or one that has its turn together.
void market_close_stands_on_an_empty_roster(double side, bool one_batch) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, b, close;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            a = put(h, tx(side, "A"));
            roster = h.cohort_open();
            h.cohort_add(roster, a);
        } else if (h.calculations == 2) {
            auto leave = leave_of(a, h);
            auto waits = roster_close(roster, no::Market{});
            if (one_batch) leave.batch = waits.batch = 1;
            put(h, leave);
            close = put(h, waits);
        } else if (h.calculations == 3) {
            CHECK(h.native_working_request(close).has_value());
            auto later = tx(side, "B");
            later.trigger = no::Limit{at(-5)};
            b = put(h, later);
            h.cohort_add(roster, b);
        }
    };
    run_rows(host, "roster-at-market-stands", side, {still, still, still, {0, 0, -6, -2}, {-3, -3, -3, -3}});
    const auto fills = fills_of(host, 4);
    CHECK(fills[2].handle() == b && fills[2].resolved_price == at(-5));
    check_close(fills[3], close, 1, at(-3));
    CHECK(fills[3].interval_index() == 4);
    CHECK(events<no::NoEffectEvent>(host).empty());
    CHECK(host.physical_position().signed_units == 0);
}

// The order that turns the position is on the roster too and is sent before the
// close at market. At 99 it sells A and one more unit. The close comes next in
// the queue and takes what its roster holds at the match: it buys that unit back
// at the same opening.
void market_close_takes_the_lot_of_a_turn(double side) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle turn, close;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            h.cohort_add(roster, put(h, tx(side, "A")));
        } else if (h.calculations == 2) {
            turn = put(h, tx(-2 * side, "turn"));
            h.cohort_add(roster, turn);
            close = put(h, roster_close(roster, no::Market{}));
        }
    };
    run(host, settings("roster-at-market-turned"), {100, 100, 100 - side});
    const auto fills = fills_of(host, 3);
    CHECK(fills[1].handle() == turn && fills[1].closed_units == 1 && fills[1].opened_units == -side);
    check_close(fills[2], close, 1, 100 - side);
    CHECK(fills[2].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    CHECK(events<no::NoEffectEvent>(host).empty());
    CHECK(host.physical_position().signed_units == 0);
}

// "A program's trail is one: what has started stays started, and its best price
// is that of the order, for every lot it closes" (docs/pages/native-engine.md).
// This one closes everything, five points behind its best price, and starts at
// 110 or at the first price it meets. One lot is held when it starts. The best
// price is 112, and a second lot is bought at 108. The stop at 112 - 5 = 107
// sells both lots in one fill, or the second alone if the first has left at 108
// by an order of its own. Version 1.16.0 does the same.
void one_trail_for_every_lot(double side, bool start, bool leaves) {
    Host host;
    no::RequestHandle first, leave, trail;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            first = put(h, tx(side, "first"));
        } else if (h.calculations == 2) {
            auto request = flat("trail");
            request.trigger = no::Trail{5, start ? std::optional{at(10)} : std::nullopt};
            trail = put(h, request);
        } else if (h.calculations == 3) {
            put(h, tx(side, "second"));
        } else if (h.calculations == 4 && leaves) {
            leave = put(h, leave_of(first, h));
        }
    };
    if (leaves) run_rows(host, "one-trail", side, {still, still, rise, rest, fall, low});
    else run_rows(host, "one-trail", side, {still, still, rise, fall, low});
    const auto fills = fills_of(host, leaves ? 4 : 3);
    CHECK(fills[1].request().label == "second" && fills[1].resolved_price == at(8));
    if (leaves) check_close(fills[2], leave, 1, at(8));
    check_close(fills.back(), trail, leaves ? 1 : 2, at(7));
    CHECK(fills.back().interval_index() == (leaves ? 4 : 3));
    CHECK(host.physical_position().signed_units == 0);
}

// The same trail for one unit, with two lots held from the start. The first lot
// leaves at 108 by an order of its own. The unit is then the second lot's, at
// 112 - 5 = 107.
void trail_for_one_unit_goes_on(double side) {
    Host host;
    no::RequestHandle first, leave, trail;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            first = put(h, tx(side, "first"));
            put(h, tx(side, "second"));
        } else if (h.calculations == 2) {
            auto request = reduce(1, "trail");
            request.trigger = no::Trail{5, at(10)};
            trail = put(h, request);
        } else if (h.calculations == 3) {
            leave = put(h, leave_of(first, h));
        }
    };
    run_rows(host, "trail-for-one", side, {still, still, rise, fall, low});
    const auto fills = fills_of(host, 4);
    check_close(fills[2], leave, 1, at(8));
    check_close(fills[3], trail, 1, at(7));
    CHECK(host.physical_position().signed_units == 0);
}

// The order machine alone, with an exit on each lot, as a script has it. There the
// trail starts for each lot anew. The first lot is sold at 107. The second, bought
// at 108, still waits for 110 and stays.
void each_lot_starts_its_own_trail(double side) {
    namespace om = pineforge::order_machine;
    om::Machine book({1, 1});
    const auto at = [side](double distance) { return 100 + distance * side; };
    const auto open = [&](const char* id, double price) {
        book.start();
        book.place(book.quote({id, id}, side > 0 ? om::Side::Buy : om::Side::Sell, 1, {}));
        REQUIRE(book.jump(price).size() == 1);
        book.start();
    };
    open("first", at(0));
    book.protect({{"trail", "trail"}, {}, QuantityIntent::all(), {{om::Price::Trail, at(10), false, 5}}});
    CHECK(book.jump(at(12)).empty());
    open("second", at(8));
    const auto fills = book.jump(at(7));
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].steps == 1 && fills[0].opened == 0 && fills[0].price == at(7));
    CHECK(book.jump(at(-10)).empty());
    REQUIRE(book.lots().size() == 1);
    CHECK(book.lots().at(0).id == "second");
}

enum class Joins { Above, Beyond, Beside, Removed };

// A roster's trail starts at 110 with A and reaches 112. A leaves at 108 by an
// order of its own. The trail stands ("Cohorts", as above) with its start and
// its best price, and B, two bars later, is under it from its first price on:
//   Above:   bought at 108, sold at 112 - 5 = 107.
//   Beyond:  bought at 104, below that stop, and sold at 104 in the same opening.
//   Beside:  a lot C that is not on the roster is held all the time. With A gone
//            the price rises to 120 and comes back to 109. The roster has not
//            seen that, so B, bought at 109, is sold at 107 as well. C stays.
//   Removed: the same, but the program takes A off the roster, and A is the lot
//            that stays. From then on the trail works on no lot.
// Version 1.16.0 sells B at the same prices above and beyond the stop.
void roster_trail_takes_the_next_lot(double side, Joins joins) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, b, leave, trail;
    const bool removed = joins == Joins::Removed;
    const bool beside = joins == Joins::Beside;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            if (beside) put(h, tx(side, "C"));
            a = put(h, tx(side, "A"));
            roster = h.cohort_open();
            h.cohort_add(roster, a);
        } else if (h.calculations == 2) {
            trail = put(h, roster_close(roster, no::Trail{5, at(10)}));
        } else if (h.calculations == 3 && removed) {
            h.cohort_remove(roster, a);
            const auto* book = NativeExecutionConsumer::settlement_book(h);
            REQUIRE(book && book->state().orders.size() == 1);
            CHECK(!book->state().orders[0].has_side());
        } else if (h.calculations == 3) {
            leave = put(h, leave_of(a, h));
        } else if (h.calculations == 4 || h.calculations == 5) {
            const auto state = h.trail_state(trail);
            REQUIRE(state && state->activated);
            near(state->best_price, at(12));
            if (h.calculations == 4) return;
            b = put(h, tx(side, "B"));
            h.cohort_add(roster, b);
        }
    };
    const char* key = "roster-trail";
    if (joins == Joins::Above) run_rows(host, key, side, {still, still, rise, rest, rest, fall, low});
    if (joins == Joins::Beyond)
        run_rows(host, key, side, {still, still, rise, rest, rest, {4, 4.2, -10, -10}, low});
    if (beside || removed)
        run_rows(host, key, side, {still, still, rise, {8, 20, 8, 9}, {9, 9, 9, 9}, {9, 9.2, -10, -10}, low});
    const auto fills = fills_of(host, beside ? 5 : removed ? 3 : 4);
    const auto& bought = fills[fills.size() - 2];
    if (!removed) check_close(fills[fills.size() - 3], leave, 1, at(8));
    CHECK(bought.handle() == b && bought.interval_index() == 5);
    CHECK(bought.resolved_price == at(joins == Joins::Above ? 8 : joins == Joins::Beyond ? 4 : 9));
    check_close(fills.back(), trail, 1, at(joins == Joins::Beyond ? 4 : 7));
    CHECK(fills.back().interval_index() == 5);
    if (joins == Joins::Beyond) CHECK(fills.back().cursor.point.ordinal == bought.cursor.point.ordinal);
    CHECK(host.physical_position().signed_units == (beside || removed ? side : 0));
}

// The best price is 103, and A leaves there. The price runs on to 105 while nothing of
// the roster is held, and the trail does not see that. B is bought at 104.5, above the
// stop at 103 - 1 = 102, and stays. From there on its prices count: the trail sells at
// 104.5 - 1 = 103.5, not at 105 - 1 = 104. Version 1.16.0 does the same.
void roster_trail_sees_nothing_without_a_lot(double side) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, b, leave, trail;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            a = put(h, tx(side, "A"));
            roster = h.cohort_open();
            h.cohort_add(roster, a);
        } else if (h.calculations == 2) {
            trail = put(h, roster_close(roster, no::Trail{1, at(2)}));
        } else if (h.calculations == 3) {
            leave = put(h, leave_of(a, h));
        } else if (h.calculations == 4) {
            const auto state = h.trail_state(trail);
            REQUIRE(state && state->activated);
            near(state->best_price, at(3));
            b = put(h, tx(side, "B"));
            h.cohort_add(roster, b);
        }
    };
    run_rows(host, "roster-trail-alone", side,
             {still, still, {0, 3, 0, 3}, {3, 5, 3, 4.5}, {4.5, 4.5, -10, -10}});
    const auto fills = fills_of(host, 4);
    check_close(fills[1], leave, 1, at(3));
    CHECK(fills[2].handle() == b && fills[2].resolved_price == at(4.5));
    check_close(fills[3], trail, 1, at(3.5));
    CHECK(fills[2].interval_index() == 4 && fills[3].interval_index() == 4);
    CHECK(host.physical_position().signed_units == 0);
}

// A close at market waits for a lot of the roster, and one more is sent a bar later. So A
// is bought and sold at one opening, at 104, and B at the next one, at 108. The trail starts
// with A. "While nothing of the roster is held, no price counts for its trail"
// (docs/pages/native-engine.md, "Cohorts"), and B is gone where the way of its bar begins,
// so 108 doesn't count. C, bought at 101, is above the stop at 104 - 4 = 100 and stays,
// whenever the program hears of its fills. Version 1.16.0 does the same.
void roster_trail_sees_no_lot_that_goes_at_its_opening(double side, bool later) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle trail, first, second;
    const auto at = [side](double distance) { return 100 + distance * side; };
    const auto joins = [&](Host& h, const char* label) { h.cohort_add(roster, put(h, tx(side, label))); };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            trail = put(h, roster_close(roster, no::Trail{4}));
            first = put(h, roster_close(roster, no::Market{}));
        } else if (h.calculations == 2) {
            second = put(h, roster_close(roster, no::Market{}));
            joins(h, "A");
        } else if (h.calculations == 3) {
            joins(h, "B");
        } else if (h.calculations == 4) {
            const auto state = h.trail_state(trail);
            REQUIRE(state && state->activated);
            near(state->best_price, at(4));
            joins(h, "C");
        }
    };
    auto setup = settings("roster-trail-at-an-opening");
    setup.order_rules.fills_told_at_next_price = later;
    run(host, setup, {at(6), at(-1), at(4), at(8), at(1)});
    const auto fills = fills_of(host, 5);
    check_close(fills[1], first, 1, at(4));
    check_close(fills[3], second, 1, at(8));
    CHECK(fills[3].cursor.point.ordinal == fills[2].cursor.point.ordinal);
    CHECK(fills[4].request().label == "C" && fills[4].resolved_price == at(1));
    CHECK(host.physical_position().signed_units == side);
}

// Fed with single trades, those of one bar in each row, behind a first bar that the run knows from before.
void run_trades(Host& h, const NativeRunSpec& setup, const std::vector<std::vector<double>>& bars) {
    REQUIRE(h.configure_native(setup).status == NativeSetupStatus::Applied);
    const double first = bars[0][0];
    const Bar before{first, first, first, first, 1, T};
    bool fed = h.stream_begin(&before, 1, "1", "1");
    std::uint64_t number = 0;
    for (std::size_t bar = 1; bar < bars.size(); ++bar) {
        const auto opens = T + std::int64_t(bar) * 60000;
        for (std::size_t i = 0; i < bars[bar].size(); ++i)
            fed = fed && h.stream_push_tick({opens + std::int64_t(i) * 1000, ++number, bars[bar][i], 1});
        fed = fed && h.stream_advance_time(opens + 60000);
    }
    CHECK(fed && h.stream_end(false));
}

enum class Heard { AtOnce, Later, InTrades };

// A calculation at 104 sells A and buys B, both at once. So the roster holds B when the next
// bar opens at 108, and that price counts, though a target takes B right there, ahead of the
// trail or behind it. C, bought at 101, is beyond the stop at 108 - 4 = 104 and is sold in
// the same opening. So it is whenever the program hears of its fills, and in a run fed with
// single trades. Version 1.16.0 does the same.
void roster_trail_sees_the_opening_at_which_its_lot_goes(double side, bool ahead, Heard heard) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, trail, target;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        const auto joins = [&](const char* label) {
            const auto member = put(h, tx(side, label));
            h.cohort_add(roster, member);
            return member;
        };
        if (h.calculations == 1) {
            roster = h.cohort_open();
            if (ahead) target = put(h, roster_close(roster, no::Limit{at(8)}));
            trail = put(h, roster_close(roster, no::Trail{4}));
            if (!ahead) target = put(h, roster_close(roster, no::Limit{at(8)}));
            a = joins("A");
        } else if (h.calculations == 2) {
            apply(h, put(h, leave_of(a, h)));
            apply(h, joins("B"));
        } else if (h.calculations == 3) {
            const auto state = h.trail_state(trail);
            REQUIRE(state && state->activated);
            near(state->best_price, at(8));
            joins("C");
        }
    };
    auto setup = settings("roster-trail-at-its-lots-opening");
    setup.order_rules.fills_told_at_next_price = heard == Heard::Later;
    if (heard == Heard::InTrades) run_trades(host, setup, {{at(4)}, {at(4)}, {at(8)}, {at(1)}});
    else run(host, setup, {at(4), at(4), at(8), at(1)});
    const auto fills = fills_of(host, 6);
    check_close(fills[3], target, 1, at(8));
    CHECK(fills[4].request().label == "C" && fills[4].resolved_price == at(1));
    check_close(fills[5], trail, 1, at(1));
    CHECK(host.physical_position().signed_units == 0);
}

// The same at a later trade of a bar. The program calculates behind each trade, and behind the
// one at 105 it buys B at once. So the roster holds B at the next trade, at 108, where the
// target takes it.
void roster_trail_sees_the_trade_at_which_its_lot_goes(double side, bool ahead) {
    struct AtTrades final : Roster {
        std::function<void(Host&)> behind_a_trade;
        void on_native_recalculate(const Bar& bar, const NativeDecisionContext& here, NativeCalculationReason why,
                                   const no::ExecutionAppliedEvent* cause) override {
            if (why == NativeCalculationReason::Tick) behind_a_trade(*this);
            else Roster::on_native_recalculate(bar, here, why, cause);
        }
    } host;
    no::CohortHandle roster{};
    no::RequestHandle a, trail, target;
    const auto at = [side](double distance) { return 100 + distance * side; };
    const auto joins = [&](Host& h, const char* label) {
        const auto member = put(h, tx(side, label));
        h.cohort_add(roster, member);
        return member;
    };
    host.behind_a_trade = [&](Host& h) {
        if (h.calculations == 2 && h.current_execution_point()->price == at(5)) apply(h, joins(h, "B"));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            if (ahead) target = put(h, roster_close(roster, no::Limit{at(8)}));
            trail = put(h, roster_close(roster, no::Trail{4}));
            if (!ahead) target = put(h, roster_close(roster, no::Limit{at(8)}));
            a = joins(h, "A");
        } else if (h.calculations == 2) {
            apply(h, put(h, leave_of(a, h)));
        } else if (h.calculations == 3) {
            const auto state = h.trail_state(trail);
            REQUIRE(state && state->activated);
            near(state->best_price, at(8));
            joins(h, "C");
        }
    };
    auto setup = settings("roster-trail-at-its-lots-trade");
    setup.calculation = NativeCalculationTrigger::EachPoint;
    run_trades(host, setup, {{at(4)}, {at(4)}, {at(5), at(8)}, {at(1)}});
    const auto fills = fills_of(host, 6);
    CHECK(fills[2].request().label == "B" && fills[2].resolved_price == at(5));
    check_close(fills[3], target, 1, at(8));
    CHECK(fills[4].request().label == "C" && fills[4].resolved_price == at(1));
    check_close(fills[5], trail, 1, at(1));
    CHECK(host.physical_position().signed_units == 0);
}

// The same trail in a run that trades behind a bar's closing calculation. A leaves
// there at 108, and B is bought there one bar later, at 104, beyond the stop at
// 112 - 5 = 107. That round is for market orders alone, so the trail has its turn at
// the next opening and sells B there, at 90. Version 1.16.0 does the same.
void roster_trail_behind_the_closing_calculation(double side) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, b, trail;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            a = put(h, tx(side, "A"));
            roster = h.cohort_open();
            h.cohort_add(roster, a);
        } else if (h.calculations == 2) {
            trail = put(h, roster_close(roster, no::Trail{5, at(10)}));
        } else if (h.calculations == 3) {
            put(h, leave_of(a, h));
        } else if (h.calculations == 4) {
            b = put(h, tx(side, "B"));
            h.cohort_add(roster, b);
        }
    };
    run_rows(host, spec("roster-trail-at-the-close"), side, {still, still, rise, {8, 8, 4, 4}, low});
    const auto fills = fills_of(host, 4);
    CHECK(fills[2].handle() == b && fills[2].resolved_price == at(4) && fills[2].interval_index() == 3);
    check_close(fills[3], trail, 1, at(-10));
    CHECK(fills[3].interval_index() == 4);
    CHECK(host.physical_position().signed_units == 0);
}

// The host names ten units at the first fill of its close. With `again` it names ten for
// what is left as well.
struct Ten final : Host {
    bool again = false;
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)
            && (again || !std::holds_alternative<no::RemainingUnits>(facts.remaining))) terms.units = 10;
        return terms;
    }
};

// Such a close has traded the four units that its roster held and goes on for 10 - 4 = 6.
void check_goes_on(const no::ExecutionAppliedEvent& fill, const no::RequestHandle& order, double price) {
    CHECK(fill.handle() == order && !fill.terminal);
    CHECK(fill.closed_units == 4 && fill.opened_units == 0 && fill.resolved_price == price);
    const auto* left = std::get_if<no::RemainingProjectionUnits>(&fill.remaining_after);
    CHECK(left && left->q == 6);
    const auto* allowed = std::get_if<no::AllowanceUnits>(&fill.allowance_after);
    CHECK(allowed && allowed->initial == 10 && allowed->left == 6);
}

// A bar that runs straight from its open to its close.
Row straight(double from, double to) {
    return {from, std::max(from, to), std::min(from, to), to};
}

// The event of a fill says what was left of the order at its turn, and what the order goes on
// with behind the fill (native_order.hpp, ExecutionAppliedEvent).
void check_left(const no::ExecutionAppliedEvent& fill, double before, double after) {
    const auto* had = std::get_if<no::AllowanceUnits>(&fill.allowance_before);
    const auto* has = std::get_if<no::AllowanceUnits>(&fill.allowance_after);
    REQUIRE(had && has);
    const auto price = fill.cursor.point.ordinal;
    CHECK(had->point_ordinal == price && had->initial == before && had->left == before);
    CHECK(has->point_ordinal == price && has->initial == before && has->left == after);
}

// It says so too where the same way has lowered the order before its turn. The way up meets
// three stops of a group that lowers: for 4 at 103, for 6 at 104 and for 10 at 105. The first
// takes its four off the others. The second has 6 - 4 = 2 left, trades them and takes them off
// the third, which has 10 - 4 - 2 = 4 left.
void event_says_what_a_group_has_left(double side) {
    Host host;
    no::RequestHandle ten, four, six;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const auto stop = [&](double units, double distance, std::int64_t member) {
            auto request = tx(units * side, "stop");
            request.trigger = no::Stop{100 + distance * side};
            request.group = no::Member{1, member, no::GroupEffect::Reduce};
            return put(h, request);
        };
        ten = stop(10, 5, 1);
        four = stop(4, 3, 2);
        six = stop(6, 4, 3);
    };
    run_rows(host, "left-by-a-group", side, {still, straight(0, 10)});
    const auto fills = fills_of(host, 3);
    CHECK(fills[0].handle() == four && fills[1].handle() == six && fills[2].handle() == ten);
    CHECK(fills[2].cursor.point.ordinal == fills[0].cursor.point.ordinal);
    check_left(fills[0], 4, 0);
    check_left(fills[1], 2, 0);
    check_left(fills[2], 4, 0);
}

// A roster's close, and the bars until it has traded the lot that its roster holds. All
// prices are in points from 100, in favour of the position.
struct Part {
    const char* name;
    no::Trigger (*trigger)(double side);
    std::vector<Row> until;
    double first;        // where the first lot is sold
    double beside, last; // the next lot's bar ends at the one, the bar behind it at the other
    double open, inside; // where what is left is sold, by the place where that lot is bought
};
const Part parts[] = {
    {"at market", [](double) { return no::Trigger{no::Market{}}; }, {still, still, still}, 0, 2, 2, 2, 2},
    {"at a limit", [](double side) { return no::Trigger{no::Limit{100 + 5 * side}}; },
     {still, still, straight(0, 6)}, 5, 2, 7, 5, 5},
    {"at a stop", [](double side) { return no::Trigger{no::Stop{100 - 5 * side}}; },
     {still, still, straight(0, -6)}, -5, -2, -7, -2, -1.5},
    {"at a stop-limit", [](double side) { return no::Trigger{no::StopLimit{100 - 5 * side, 100 - 4 * side}}; },
     {still, still, straight(0, -6), straight(-6, -3)}, -4, -5, -2, -4, -4},
    // Its best price is 6, and it stays one point behind that.
    {"at a trail", [](double side) { return no::Trigger{no::Trail{1, 100 + 4 * side}}; },
     {still, still, straight(0, 6), straight(6, 3)}, 5, 8, 2, 8, 8.5},
};

enum class Bought { Open, Inside, Behind, Again, Kept };

// "A close on a roster stands until it has traded its units" ("Cohorts", as above). This
// one is for ten, and its roster holds A with four. It sells those and waits with
// 10 - 4 = 6. B joins with eight and the close sells six of them: 8 - 6 = 2 stay. A limit
// waits for its price again. A stop that has traded has been met, and so has a trail's:
// they sell at once where B is bought. At market it needs an opening, as always.
//   Open:   B is bought at an opening that has not reached the close's price.
//   Inside: at a limit half a point before that, inside the bar.
//   Behind: behind the closing calculation, in a run that trades there.
//   Again:  as Open, but the host names ten units for the six that are left. The close is
//           refused where they would have been sold, and ends. B keeps its eight.
//   Kept:   as Open, but the program has replaced the close and kept its trigger state, "an
//           already active stop" as well (native_order.hpp, ReplaceOptions). The new one is
//           for ten units of its own: it sells B's eight and waits with 10 - 8 = 2.
// Version 1.16.0 does the same.
void roster_close_waits_with_what_is_left(double side, const Part& part, Bought bought) {
    Ten host;
    host.again = bought == Bought::Again;
    no::CohortHandle roster{};
    no::RequestHandle b, first, close;
    const auto at = [side](double distance) { return 100 + distance * side; };
    const bool inside = bought == Bought::Inside, behind = bought == Bought::Behind, kept = bought == Bought::Kept;
    auto rows = part.until;
    if (behind) rows.push_back(straight(rows.back().close, part.beside)); // B is bought at its end
    const int sent = int(rows.size());
    rows.push_back(straight(part.beside + (inside ? 1 : 0), part.beside));
    rows.push_back(straight(part.beside, part.last));
    rows.push_back(straight(part.last, part.last));
    const int last = int(rows.size());
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            h.cohort_add(roster, put(h, tx(4 * side, "A")));
        } else if (h.calculations == 2) {
            first = close = put(h, roster_close(roster, part.trigger(side)));
        }
        if (h.calculations == sent) {
            CHECK(h.physical_position().signed_units == 0 && h.native_working_request(close).has_value());
            if (kept) {
                no::ReplaceOptions options;
                options.retain_trigger_state = true;
                const auto replaced = h.replace(close, roster_close(roster, part.trigger(side)), options);
                REQUIRE(replaced.successor);
                close = *replaced.successor;
            }
            auto next = tx(8 * side, "B");
            if (inside) next.trigger = no::Limit{at(part.beside + .5)};
            b = put(h, next);
            h.cohort_add(roster, b);
        }
        if (h.calculations == last) CHECK(h.native_working_request(close).has_value() == kept);
    };
    run_rows(host, behind ? spec("roster-part") : settings("roster-part"), side, rows);
    const auto fills = fills_of(host, host.again ? 3 : 4);
    check_goes_on(fills[1], first, at(part.first));
    const double entry = inside ? part.beside + .5 : part.beside;
    const double exit = inside ? part.inside : part.open;
    CHECK(fills[2].handle() == b && fills[2].opened_units == 8 * side && fills[2].resolved_price == at(entry));
    const int bar = fills[2].interval_index() + (exit == entry ? 0 : 1);
    if (host.again) {
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(refused.size() == 1);
        CHECK(refused[0].handle() == close && refused[0].reason == no::MatchRejectReason::InvalidTerms);
        CHECK(refused[0].cursor.point.interval_index == bar);
    } else if (kept) {
        CHECK(fills[3].handle() == close && !fills[3].terminal && fills[3].closed_units == 8);
        CHECK(fills[3].resolved_price == at(exit) && fills[3].interval_index() == bar);
    } else {
        check_close(fills[3], close, 6, at(exit));
        CHECK(fills[3].interval_index() == bar);
    }
    CHECK(host.physical_position().signed_units == (host.again ? 8 : kept ? 0 : 2) * side);
}

// One way gives such a close two turns. It stands at 104, sells the four that its roster holds
// and goes on for 10 - 4 = 6. At 107 a stop buys six more for the roster, and the close sells
// them on the same way. Its second event says 6, not the ten with which the first turn began.
void event_says_what_the_first_turn_has_left(double side) {
    Ten host;
    no::CohortHandle roster{};
    no::RequestHandle close;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            h.cohort_add(roster, put(h, tx(4 * side, "A")));
        } else if (h.calculations == 2) {
            close = put(h, roster_close(roster, no::Limit{100 + 4 * side}));
            auto next = tx(6 * side, "B");
            next.trigger = no::Stop{100 + 7 * side};
            h.cohort_add(roster, put(h, next));
        }
    };
    run_rows(host, "left-by-the-first-turn", side, {still, still, straight(0, 10)});
    const auto fills = fills_of(host, 4);
    check_goes_on(fills[1], close, 100 + 4 * side);
    CHECK(fills[3].handle() == close && fills[3].terminal && fills[3].closed_units == 6);
    CHECK(fills[3].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    check_left(fills[1], 10, 6);
    check_left(fills[3], 6, 0);
}

// The same close stands at 105 in a group with a stop at 91 for nine units. A lot C of 20
// is held beside the roster. The close sells A's four and goes on.
//   Cancel: it has not ended, so it ends nobody. The stop sells nine units of C, and that
//           ends the close while it still waits for B: 20 - 9 = 11 of C and B's eight stay.
//   Reduce: each takes what it has sold off the other. The stop sells 9 - 4 = 5 of C, and
//           the close is left with 6 - 5 = 1, which it sells of B at 105.
// Version 1.16.0 does the same.
void part_of_a_roster_close_in_a_group(double side, no::GroupEffect effect) {
    Ten host;
    no::CohortHandle roster{};
    no::RequestHandle close, stop;
    const bool cancel = effect == no::GroupEffect::Cancel;
    const auto at = [side](double distance) { return 100 + distance * side; };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            h.cohort_add(roster, put(h, tx(4 * side, "A")));
            put(h, tx(20 * side, "C"));
        } else if (h.calculations == 2) {
            auto request = roster_close(roster, no::Limit{at(5)});
            request.group = no::Member{1, 1, effect};
            close = put(h, request);
            request = reduce(9, "stop");
            request.trigger = no::Stop{at(-9)};
            request.group = no::Member{1, 2, effect};
            stop = put(h, request);
        } else if (h.calculations == 4) {
            h.cohort_add(roster, put(h, tx(8 * side, "B")));
        }
    };
    run_rows(host, "roster-part-in-a-group", side,
             {still, still, straight(0, 6), straight(6, -10), straight(-10, 2), straight(2, 7)});
    const auto fills = fills_of(host, cancel ? 5 : 6);
    check_goes_on(fills[2], close, at(5));
    check_close(fills[3], stop, cancel ? 9 : 5, at(-9));
    CHECK(fills[4].request().label == "B" && fills[4].resolved_price == at(-10));
    const auto cuts = events<no::ReservationReducedEvent>(host);
    if (cancel) {
        CHECK(cuts.empty());
        check_ended_by_group(host, close, fills[3]);
        CHECK(host.physical_position().signed_units == (11 + 8) * side);
        return;
    }
    REQUIRE(cuts.size() == 2);
    CHECK(cuts[0].recipient == stop && cuts[0].actual_deduction == 4 && cuts[0].cause.ordinal == fills[2].ordinal);
    CHECK(cuts[1].recipient == close && cuts[1].actual_deduction == 5 && cuts[1].cause.ordinal == fills[3].ordinal);
    CHECK(events<no::CancelledEvent>(host).empty());
    check_close(fills[5], close, 1, at(5));
    CHECK(fills[5].interval_index() == 5);
    CHECK(host.physical_position().signed_units == (15 + 7) * side);
}

// "The side of a close is that of the lots it closes: none, no side" (order_machine.hpp).
// A limit at 110 has met A, a long lot, when the program takes A off the roster. B is on
// it and sells two units at 100: A's, and one that it opens short. For that one the close
// buys, and a limit that buys at 110 is reached at 100. It trades at that opening.
// Version 1.16.0 does the same.
void roster_close_takes_the_side_of_its_next_lot(double side) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, b, close;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            a = put(h, tx(side, "A"));
            h.cohort_add(roster, a);
        } else if (h.calculations == 2) {
            close = put(h, roster_close(roster, no::Limit{100 + 10 * side}));
        } else if (h.calculations == 3) {
            h.cohort_remove(roster, a);
            b = put(h, tx(-2 * side, "B"));
            h.cohort_add(roster, b);
        }
    };
    run(host, settings("roster-side"), {100, 100, 100, 100, 100});
    const auto fills = fills_of(host, 3);
    CHECK(fills[1].handle() == b && fills[1].closed_units == 1 && fills[1].opened_units == -side);
    check_close(fills[2], close, 1, 100);
    CHECK(fills[2].cursor.point.ordinal == fills[1].cursor.point.ordinal);
    CHECK(host.physical_position().signed_units == 0);
}

enum class Change { Added, Replaced, Removed };

// A close on a roster takes what the roster holds at the match, and a
// replacement names the same member as the order it replaced
// (docs/pages/native-engine.md, "Cohorts"). The limit at 110 is sent first and
// the roster changes behind it. It asks for everything it finds there.
//   Added:    A's two units, then B joins with one: 2 + 1 = 3.
//   Replaced: A is replaced before it fills, so its lot has another number: 2.
//   Removed:  A leaves with its two units still held: B's one.
void roster_changes_behind_its_close(double side, Change change) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, close;
    host.calculation = [&](Host& h) {
        const auto join = [&](double units, const char* label) {
            const auto opening = put(h, tx(units, label));
            h.cohort_add(roster, opening);
            return opening;
        };
        if (h.calculations == 1) {
            roster = h.cohort_open();
            if (change == Change::Replaced) {
                auto waiting = tx(2 * side, "A");
                waiting.trigger = no::Limit{100 - 50 * side};
                a = put(h, waiting);
                h.cohort_add(roster, a);
            } else {
                a = join(2 * side, "A");
                if (change == Change::Removed) join(side, "B");
            }
        } else if (h.calculations == 2) {
            close = put(h, roster_close(roster, no::Limit{100 + 10 * side}));
        } else if (h.calculations == 3) {
            if (change == Change::Added) join(side, "B");
            if (change == Change::Removed) h.cohort_remove(roster, a);
            if (change == Change::Replaced) {
                const auto result = h.replace(a, tx(2 * side, "A"));
                REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
                CHECK(*result.successor != a);
            }
        }
    };
    run(host, settings("roster-changes"), {100, 100, 100, 100, 100 + 10 * side});
    const double sold = change == Change::Added ? 3 : change == Change::Replaced ? 2 : 1;
    const auto fills = fills_of(host, change == Change::Replaced ? 2 : 3);
    check_close(fills.back(), close, sold, 100 + 10 * side);
    CHECK(host.physical_position().signed_units == (change == Change::Removed ? 2 * side : 0));
}

// Two hundred openings join the roster behind its close and are cancelled again. The
// others stay what they were. A and C are held and leave the roster, C by the handle
// that it had before it was replaced. B still waits at 95 and trades there. So the
// close at 110 finds B's one unit alone ("Cohorts", as above).
void roster_outlives_its_cancelled_members(double side) {
    Roster host;
    no::CohortHandle roster{};
    no::RequestHandle a, c, close;
    host.calculation = [&](Host& h) {
        const auto join = [&](double units, const char* label, no::Trigger trigger) {
            auto request = tx(units, label);
            request.trigger = std::move(trigger);
            const auto opening = put(h, request);
            h.cohort_add(roster, opening);
            return opening;
        };
        const no::Limit far{100 - 50 * side};
        if (h.calculations == 1) {
            roster = h.cohort_open();
            a = join(2 * side, "A", no::Market{});
            c = join(4 * side, "C", far);
            REQUIRE(h.replace(c, tx(4 * side, "C")).successor);
        } else if (h.calculations == 2) {
            close = put(h, roster_close(roster, no::Limit{100 + 10 * side}));
            join(side, "B", no::Limit{100 - 5 * side});
            for (int i = 0; i < 200; ++i)
                REQUIRE(h.cancel(join(side, "gone", far)).status == no::CancelStatus::Cancelled);
            h.cohort_remove(roster, a);
            h.cohort_remove(roster, c);
        }
    };
    run(host, settings("roster-outlives"), {100, 100, 100, 100 - 5 * side, 100 + 10 * side});
    const auto fills = fills_of(host, 4);
    check_close(fills[3], close, 1, 100 + 10 * side);
    CHECK(host.physical_position().signed_units == 6 * side);
}

// A is on two rosters and leaves both as the first one's stop sells it. The other
// one's limit stands with nothing held and sells the next lot ("Cohorts", as above).
void one_lot_on_two_rosters(double side) {
    Roster host;
    no::CohortHandle first{}, second{};
    no::RequestHandle stop, limit;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            first = h.cohort_open();
            second = h.cohort_open();
            const auto a = put(h, tx(2 * side, "A"));
            h.cohort_add(first, a);
            h.cohort_add(second, a);
        } else if (h.calculations == 2) {
            stop = put(h, roster_close(first, no::Stop{100 - 3 * side}));
            limit = put(h, roster_close(second, no::Limit{100 + 10 * side}));
        } else if (h.calculations == 3) {
            h.cohort_add(second, put(h, tx(side, "B")));
        }
    };
    run(host, settings("two-rosters"), {100, 100, 100 - 4 * side, 100, 100 + 10 * side});
    const auto fills = fills_of(host, 4);
    check_close(fills[1], stop, 2, 100 - 4 * side);
    check_close(fills[3], limit, 1, 100 + 10 * side);
    CHECK(host.physical_position().signed_units == 0);
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const auto row = [side](const std::string& name, const std::function<void()>& body) {
            const std::string label = (side > 0 ? "long, " : "short, ") + name;
            test(label.c_str(), body);
        };
        row("a cut leaves the older limit its place", [=] { place_kept_through_a_cut(side); });
        row("two stops jumped over, the older one first", [=] { older_leg_first(side, false); });
        row("a trail and a stop jumped over, the older one first", [=] { older_leg_first(side, true); });
        for (const auto effect : {no::GroupEffect::Cancel, no::GroupEffect::Reduce}) {
            const std::string group = effect == no::GroupEffect::Cancel ? " in a cancel group" : " in a reduce group";
            row("a stop-limit leg" + group, [=] { bracket_with_stop_limit(side, effect); });
            row("a trail without a start beside a stop" + group,
                [=] { trail_ends_before_its_start(side, Beside::Stop, effect); });
            row("a trail without a start beside a stop-limit" + group,
                [=] { trail_ends_before_its_start(side, Beside::StopLimit, effect); });
            row("a trail without a start beside a limit on everything" + group,
                [=] { trail_ends_before_its_start(side, Beside::Unowned, effect); });
        }
        row("half of what an opening still holds", [=] { share_after_a_cut(side); });
        row("a close on an empty roster keeps its place", [=] { roster_close_keeps_its_place(side, false); });
        row("a close on an emptied roster keeps its place", [=] { roster_close_keeps_its_place(side, true); });
        for (const bool beside : {true, false}) {
            const std::string book = beside ? ", beside another lot" : ", with nothing held";
            row("a roster's close waits for its next lot" + book,
                [=] { roster_close_waits_for_the_next(side, beside, Next::Waits); });
            row("a roster's close stands when that lot is cancelled" + book,
                [=] { roster_close_waits_for_the_next(side, beside, Next::Cancelled); });
            row("a roster's close waits for a lot that is sent later" + book,
                [=] { roster_close_waits_for_the_next(side, beside, Next::Later); });
            row("a roster's close waits for a lot that is traded at once" + book,
                [=] { roster_close_waits_for_the_next(side, beside, Next::AtOnce); });
            row("a roster's close stands behind an older stop at its price" + book,
                [=] { roster_close_waits_for_the_next(side, beside, Next::AfterStop); });
        }
        row("a met stop-limit keeps its limit when its lot is sold",
            [=] { met_stop_limit_takes_the_next(side, Loss::Left); });
        row("a met stop-limit keeps its limit when its lot leaves the roster",
            [=] { met_stop_limit_takes_the_next(side, Loss::Removed); });
        row("a met stop-limit keeps its limit when its lot leaves by its first handle",
            [=] { met_stop_limit_takes_the_next(side, Loss::Withdrawn); });
        row("a met stop-limit keeps its limit through a turn",
            [=] { met_stop_limit_takes_the_next(side, Loss::Turned); });
        row("a group ends a roster's waiting close", [=] { group_ends_a_waiting_roster_close(side, false); });
        row("a group ends a roster's waiting close at market",
            [=] { group_ends_a_waiting_roster_close(side, true); });
        row("a roster's close at market waits for the next open",
            [=] { market_close_of_a_roster_waits_for_the_open(side); });
        row("a roster's close at market stands while nothing is held",
            [=] { market_close_stands_on_an_empty_roster(side, false); });
        row("a roster's close at market stands when its own batch has sold the lot",
            [=] { market_close_stands_on_an_empty_roster(side, true); });
        row("a roster's close at market takes the lot of a turn",
            [=] { market_close_takes_the_lot_of_a_turn(side); });
        for (const bool start : {true, false}) {
            const std::string trail = start ? "a trail with a start price" : "a trail without a start price";
            row(trail + " sells two lots at once", [=] { one_trail_for_every_lot(side, start, false); });
            row(trail + " goes on for the second lot alone", [=] { one_trail_for_every_lot(side, start, true); });
        }
        row("a trail for one unit goes on when the first lot leaves",
            [=] { trail_for_one_unit_goes_on(side); });
        row("an exit on each lot starts its trail anew",
            [=] { each_lot_starts_its_own_trail(side); });
        row("a roster's trail keeps its stop for the next lot",
            [=] { roster_trail_takes_the_next_lot(side, Joins::Above); });
        row("a roster's trail sells the next lot at once beyond its stop",
            [=] { roster_trail_takes_the_next_lot(side, Joins::Beyond); });
        row("a roster's trail does not follow a lot beside it",
            [=] { roster_trail_takes_the_next_lot(side, Joins::Beside); });
        row("a roster's trail lets a lot go that leaves the roster",
            [=] { roster_trail_takes_the_next_lot(side, Joins::Removed); });
        row("a roster's trail sees no price while nothing of its roster is held",
            [=] { roster_trail_sees_nothing_without_a_lot(side); });
        for (const bool later : {false, true})
            row(std::string("a roster's trail sees no lot that goes at its opening") + (later ? ", told later" : ""),
                [=] { roster_trail_sees_no_lot_that_goes_at_its_opening(side, later); });
        for (const auto heard : {Heard::AtOnce, Heard::Later, Heard::InTrades}) {
            const std::string how = heard == Heard::Later ? ", told later" : heard == Heard::InTrades ? ", single trades" : "";
            row("a roster's trail sees the opening at which its lot goes" + how,
                [=] { roster_trail_sees_the_opening_at_which_its_lot_goes(side, /*ahead=*/false, heard); });
            row("a roster's trail sees the opening at which its lot goes ahead of it" + how,
                [=] { roster_trail_sees_the_opening_at_which_its_lot_goes(side, /*ahead=*/true, heard); });
        }
        for (const bool ahead : {false, true})
            row(std::string("a roster's trail sees the trade at which its lot goes") + (ahead ? " ahead of it" : ""),
                [=] { roster_trail_sees_the_trade_at_which_its_lot_goes(side, ahead); });
        row("a roster's trail waits for the opening behind the closing calculation",
            [=] { roster_trail_behind_the_closing_calculation(side); });
        for (const auto& part : parts) {
            const std::string close = std::string("a roster's close ") + part.name;
            row(close + " waits with what is left",
                [&] { roster_close_waits_with_what_is_left(side, part, Bought::Open); });
            row(close + " waits with what is left, the next lot bought inside a bar",
                [&] { roster_close_waits_with_what_is_left(side, part, Bought::Inside); });
            row(close + " is refused units named twice",
                [&] { roster_close_waits_with_what_is_left(side, part, Bought::Again); });
            row(close + " keeps in a replacement what it has reached",
                [&] { roster_close_waits_with_what_is_left(side, part, Bought::Kept); });
        }
        row("a roster's close at market waits with what is left, right behind a calculation",
            [=] { roster_close_waits_with_what_is_left(side, parts[0], Bought::Behind); });
        row("the event of a fill says what a group has left of its order",
            [=] { event_says_what_a_group_has_left(side); });
        row("the event of a second fill says what the first has left of their order",
            [=] { event_says_what_the_first_turn_has_left(side); });
        row("a part of a roster's close ends nobody in a cancel group",
            [=] { part_of_a_roster_close_in_a_group(side, no::GroupEffect::Cancel); });
        row("a part of a roster's close lowers the others in a reduce group",
            [=] { part_of_a_roster_close_in_a_group(side, no::GroupEffect::Reduce); });
        row("a roster's close takes the side of its next lot",
            [=] { roster_close_takes_the_side_of_its_next_lot(side); });
        row("a member joins the roster behind its close",
            [=] { roster_changes_behind_its_close(side, Change::Added); });
        row("a member is replaced behind its close",
            [=] { roster_changes_behind_its_close(side, Change::Replaced); });
        row("a member leaves the roster behind its close",
            [=] { roster_changes_behind_its_close(side, Change::Removed); });
        row("a roster outlives two hundred cancelled members",
            [=] { roster_outlives_its_cancelled_members(side); });
        row("a lot on two rosters leaves both", [=] { one_lot_on_two_rosters(side); });
    }
    return failures ? 1 : 0;
}
