// SPDX-License-Identifier: Apache-2.0
// A market order is a member of its group like any other order: its fill ends
// (or lowers) the others, and theirs ends (or lowers) it while it waits.
// Version 1.16.0 did the same. Every row runs as a long and as its mirror
// image.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include "queued_units.hpp"

#include <algorithm>
#include <string>
#include <vector>

using namespace r4_test;

namespace {
using Effect = no::GroupEffect;

no::Request member(no::Request request, std::int64_t cohort, Effect effect,
                   no::Trigger trigger = no::Market{}) {
    request.trigger = trigger;
    request.group = no::Member{7, cohort, effect};
    return request;
}

// Orders sent by a calculation trade at the next opening. All prices mirror
// around 100.
NativeRunSpec settings() {
    auto setup = spec("market-group-member");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

// `count` quiet bars at 100, one that goes to 103, back to 95 and ends at 97,
// and a quiet bar there. For a short the same bar goes to 97, 105 and 103.
void run_wide(Host& host, double side, int count) {
    REQUIRE(host.configure_native(settings()).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    const auto add = [&](double open, double first, double second, double close) {
        bars.push_back({open, std::max({open, first, second}), std::min({open, first, second}), close, 1,
                        T + int64_t(bars.size()) * 60000});
    };
    for (int i = 0; i < count; ++i) add(100, 100, 100, 100);
    const double end = 100 - side * 3;
    add(100, 100 + side * 3, 100 - side * 5, end);
    add(end, end, end, end);
    host.run(bars.data(), int(bars.size()));
    completed(host);
}

enum class Close { Everything, OneUnit, PlainUnit };

no::Request close_of(Close kind, double side) {
    if (kind == Close::Everything) return flat("close");
    return kind == Close::OneUnit ? reduce(1, "close") : tx(-side, "close");
}

const char* name(Close kind) {
    if (kind == Close::Everything) return "a close of everything";
    return kind == Close::OneUnit ? "a close of one unit" : "a plain sale of one unit";
}

// Two units are held from 100. A stop at 96 and a limit at 104, each a plain
// order for two units, stand in the group of a market order that closes. The
// last two bars stand at their prices. Outside the group the market order would
// leave both at two units, and the stop would open the other side:
// 2 - 2 - 2 = -2 behind a close of everything, 2 - 1 - 2 = -1 behind one unit.
void close_at_market(double side, Effect effect, Close kind, bool at_once) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const double closed = kind == Close::Everything ? 2 : 1;
    // The cancel group ends the others. The other group leaves 2 - 1 = 1 unit
    // in each of them, or 2 - 2 = 0, which ends them too.
    const double left = effect == Effect::Cancel ? 0 : 2 - closed;
    Host host;
    no::RequestHandle stop, limit, close;
    const auto others = [&](Host& h) {
        const auto* book = NativeExecutionConsumer::settlement_book(h);
        REQUIRE(book);
        for (const auto& other : {stop, limit}) {
            CHECK(bool(h.native_working_request(other)) == (left > 0));
            CHECK(queued_units(*book, other) == left);
        }
        // The last member frees the name of the group.
        CHECK(book->state().groups.empty() == (left == 0));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(2 * side));
        if (h.calculations == 2) {
            stop = put(h, member(tx(-2 * side, "stop"), 1, effect, no::Stop{at(-4)}));
            limit = put(h, member(tx(-2 * side, "limit"), 2, effect, no::Limit{at(4)}));
            close = put(h, member(close_of(kind, side), 3, effect));
            if (at_once) {
                apply(h, close);
                others(h);
            }
        }
        if (h.calculations == 3) others(h);
    };
    run(host, settings(), {100, 100, 100, at(-4), at(4)});
    completed(host);
    CHECK(host.calculations == 5);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == (left > 0 ? 3u : 2u));
    CHECK(fills[1].handle() == close && fills[1].resolved_price == 100);
    CHECK(fills[1].closed_units == closed && fills[1].opened_units == 0);
    // The stop sells the one unit that is left, and its fill takes the limit's
    // last one: 1 - 1 = 0.
    if (left > 0) {
        CHECK(fills[2].handle() == stop && fills[2].resolved_price == at(-4));
        CHECK(fills[2].closed_units == 1 && fills[2].opened_units == 0);
    }
    near(host.physical_position().signed_units, side * (2 - closed - left));
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == (left > 0 ? 1u : 2u));
    for (const auto& row : gone) {
        CHECK(row.reason == no::CancelReason::Group && row.cause);
        if (row.cause) CHECK(row.cause->ordinal == fills.back().ordinal);
    }
}

// Two units are held from 100 and the next bar opens at 95, beyond the stop at
// 96. The market order was sent first, so it trades first and ends the stop.
// Outside the group the stop would sell two more at the same opening.
void one_opening(double side, Close kind) {
    Host host;
    no::RequestHandle close;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(2 * side));
        if (h.calculations != 2) return;
        close = put(h, member(close_of(kind, side), 1, Effect::Cancel));
        put(h, member(tx(-2 * side, "stop"), 2, Effect::Cancel, no::Stop{100 - side * 4}));
    };
    run(host, settings(), {100, 100, 100 - side * 5});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == close && fills[1].resolved_price == 100 - side * 5);
    near(host.physical_position().signed_units, kind == Close::Everything ? 0 : side);
}

// An entry of three units trades at 102 on the way. Its notice sends a stop for
// two units at 96 and a market order for three, which waits for the next
// opening. The bar comes back to 96 first: 3 - 2 = 1 unit is held. The cancel
// group ends the market order. In the other group 3 - 2 = 1 unit is left of it,
// and it closes the last one at 97. Outside the group a plain market order
// would sell three: 1 - 3 = -2. The queue holds the units that it names from its
// call on, and the group lowers them there.
void waits_at_market(double side, Effect effect, bool plain) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const bool cancels = effect == Effect::Cancel;
    Host host;
    no::RequestHandle entry, stop, market;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto request = tx(3 * side);
        request.trigger = no::Stop{at(2)};
        entry = put(h, request);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        const auto* book = NativeExecutionConsumer::settlement_book(h);
        REQUIRE(book);
        if (fill.handle() == entry) {
            stop = put(h, member(tx(-2 * side, "stop"), 1, effect, no::Stop{at(-4)}));
            market = put(h, member(plain ? tx(-3 * side, "market") : reduce(3, "market"), 2, effect));
            CHECK(queued_units(*book, market) == 3);
        } else if (fill.handle() == stop) {
            CHECK(bool(h.native_working_request(market)) == !cancels);
            CHECK(queued_units(*book, market) == (cancels ? 0 : 1));
        }
    };
    run_wide(host, side, 1);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == (cancels ? 2u : 3u));
    CHECK(fills[0].handle() == entry && fills[0].resolved_price == at(2));
    CHECK(fills[1].handle() == stop && fills[1].resolved_price == at(-4));
    CHECK(fills[1].closed_units == 2 && fills[1].opened_units == 0);
    const auto gone = events<no::CancelledEvent>(host);
    const auto cuts = events<no::ReservationReducedEvent>(host);
    if (cancels) {
        REQUIRE(gone.size() == 1 && gone[0].cause);
        CHECK(gone[0].handle() == market && gone[0].reason == no::CancelReason::Group);
        CHECK(gone[0].cause->ordinal == fills[1].ordinal && cuts.empty());
    } else {
        REQUIRE(cuts.size() == 1);
        CHECK(cuts[0].recipient == market && cuts[0].cause.ordinal == fills[1].ordinal);
        CHECK(cuts[0].before.q == 3 && cuts[0].actual_deduction == 2);
        CHECK(fills[2].handle() == market && fills[2].resolved_price == at(-3));
        CHECK(fills[2].closed_units == 1 && fills[2].opened_units == 0);
        CHECK(gone.empty());
    }
    near(host.physical_position().signed_units, cancels ? side : 0);
}

// A market entry of one unit and an entry of one unit at a stop, on the same
// side at 102 or on the other side at 96, stand in one group. The wide bar
// reaches both prices. Sent by the first calculation, the market order trades
// at the next opening and ends the stop. Sent from the notice of an entry at
// 101, it has to wait: the stop trades first and ends it. Outside the group
// both would trade.
void two_entries(double side, Effect effect, bool same_side, bool waits) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const double units = same_side ? side : -side, level = same_side ? at(2) : at(-4);
    Host host;
    no::RequestHandle first, market, stop;
    const auto send = [&](Host& h) {
        market = put(h, member(tx(side, "market"), 1, effect));
        stop = put(h, member(tx(units, "stop"), 2, effect, no::Stop{level}));
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1 && !waits) send(h);
        if (h.calculations != 2 || !waits) return;
        auto request = tx(side, "first");
        request.trigger = no::Stop{at(1)};
        first = put(h, request);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (waits && fill.handle() == first) send(h);
    };
    run_wide(host, side, 2);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == (waits ? 2u : 1u));
    CHECK(fills.back().handle() == (waits ? stop : market));
    CHECK(fills.back().resolved_price == (waits ? level : 100));
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1 && gone[0].cause);
    CHECK(gone[0].handle() == (waits ? market : stop) && gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause->ordinal == fills.back().ordinal);
    near(host.physical_position().signed_units, waits ? side + units : side);
}

// Two units are held from 100. A stop at 96 and a second order stand in one
// group, each for two units. The second one is replaced, from a limit at 104 to
// the market or back. The next bar stands at 104, where it trades either way
// and ends the stop. The last bar stands at 96.
void replaced(double side, Effect effect, bool to_market) {
    const auto at = [side](double distance) { return 100 + side * distance; };
    const auto second = [&](bool market) {
        return member(tx(-2 * side, "second"), 2, effect,
                      market ? no::Trigger{no::Market{}} : no::Trigger{no::Limit{at(4)}});
    };
    Host host;
    no::RequestHandle stop, moved;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(2 * side));
        if (h.calculations != 2) return;
        stop = put(h, member(tx(-2 * side, "stop"), 1, effect, no::Stop{at(-4)}));
        const auto result = h.replace(put(h, second(!to_market)), second(to_market));
        REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
        moved = *result.successor;
        CHECK(h.native_working_request(stop));
    };
    run(host, settings(), {100, 100, at(4), at(-4)});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == moved && fills[1].resolved_price == at(4));
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == stop && gone[0].reason == no::CancelReason::Group);
    near(host.physical_position().signed_units, 0);
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string mode = side > 0 ? "long, " : "short, ";
        for (const auto kind : {Close::Everything, Close::OneUnit, Close::PlainUnit}) {
            test((mode + name(kind) + " and a stop at one opening").c_str(),
                 [&] { one_opening(side, kind); });
        }
        for (const auto effect : {Effect::Cancel, Effect::Reduce}) {
            const std::string row = mode + (effect == Effect::Cancel ? "cancel group, " : "reduce group, ");
            for (const auto kind : {Close::Everything, Close::OneUnit, Close::PlainUnit}) {
                for (const bool at_once : {false, true}) {
                    test((row + name(kind) + (at_once ? " at once" : " at the next opening")).c_str(),
                         [&] { close_at_market(side, effect, kind, at_once); });
                }
            }
            for (const bool plain : {true, false}) {
                test((row + (plain ? "a plain order waits at market" : "a close waits at market")).c_str(),
                     [&] { waits_at_market(side, effect, plain); });
            }
            for (const bool same_side : {true, false}) {
                for (const bool waits : {false, true}) {
                    test((row + "two entries, " + (same_side ? "one side, " : "both sides, ")
                          + (waits ? "the stop first" : "the market order first")).c_str(),
                         [&] { two_entries(side, effect, same_side, waits); });
                }
            }
            for (const bool to_market : {true, false}) {
                test((row + (to_market ? "a limit becomes a market order" : "a market order becomes a limit")).c_str(),
                     [&] { replaced(side, effect, to_market); });
            }
        }
    }
    return failures ? 1 : 0;
}
