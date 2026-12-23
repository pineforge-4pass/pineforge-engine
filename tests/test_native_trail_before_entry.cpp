// SPDX-License-Identifier: Apache-2.0
// A trail without an owner meets its lots at its first turn, like every other
// close. Sent ahead of an entry that trades behind the same calculation, it has
// that turn at the next opening and starts on the lot. Ahead of an entry that
// trades at the next opening it finds nothing there and ends without effect.
//
// Every row runs as a long and as its mirror image about 100.
#include "native_current_fixture.hpp"

#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace {
using namespace r4_test;

// One bar for each pair of neighbouring prices, walked in one stretch.
void play(Host& host, NativeCloseExecution mode, const std::vector<double>& path) {
    auto setup = spec("trail-before-entry");
    setup.close_execution = mode;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (std::size_t i = 1; i < path.size(); ++i) {
        const double open = path[i - 1], close = path[i];
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + int64_t(bars.size()) * 60000});
    }
    host.run(bars.data(), int(bars.size()));
    completed(host);
}

no::Request trailing(double side) {
    auto request = flat("trail");
    request.trigger = no::Trail{2, 100 + 3 * side};
    return request;
}

enum class Peers { None, Cancel, Reduce };

// The trail is sent first and the market order behind it, in one calculation.
// The entry trades at 100, at this close or at the next open. The price rises
// to 107, past the start at 103. On the lot of this close the trail sells two
// points behind the best price, at 107 - 2 = 105 on the way back. In one cancel
// group with that entry it ends at the entry's fill, and the lot stays open. At
// the next open its own turn comes first and finds nothing.
void trail_then_entry(double side, NativeCloseExecution mode, Peers peers) {
    Host host;
    no::RequestHandle trail, entry;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        auto close = trailing(side);
        auto open = tx(side, "entry");
        if (peers != Peers::None) {
            const auto effect = peers == Peers::Cancel ? no::GroupEffect::Cancel : no::GroupEffect::Reduce;
            close.group = no::Member{1, 1, effect};
            open.group = no::Member{1, 2, effect};
        }
        trail = put(h, close);
        entry = put(h, open);
    };
    play(host, mode, {100, 100, 100 + 7 * side, 100});
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(!fills.empty());
    CHECK(fills[0].handle() == entry && fills[0].opened_units == side && fills[0].resolved_price == 100);
    if (mode == NativeCloseExecution::NextEligiblePoint) {
        // expectation corrected: the trail closed the lot at 105, or ended with its
        // group at the entry's fill -> it ends before the entry trades, because "With
        // nothing held at that turn it ends with `NoEffectEvent`, whatever opens behind
        // it" (docs/pages/native-engine.md), as in version 1.16.0.
        const auto none = events<no::NoEffectEvent>(host);
        REQUIRE(fills.size() == 1 && none.size() == 1);
        CHECK(none[0].definition->handle == trail && none[0].ordinal < fills[0].ordinal);
        CHECK(events<no::CancelledEvent>(host).empty());
        CHECK(host.physical_position().signed_units == side);
        return;
    }
    if (peers == Peers::Cancel) {
        // expectation corrected: the trail closed the lot at 105 -> it ends at the
        // entry's fill, because "a market order is a member of its group like any
        // other order" (include/pineforge/native_order.hpp, Member).
        const auto gone = events<no::CancelledEvent>(host);
        REQUIRE(fills.size() == 1 && gone.size() == 1);
        CHECK(gone[0].handle() == trail && gone[0].reason == no::CancelReason::Group);
        CHECK(gone[0].cause && gone[0].cause->ordinal == fills[0].ordinal);
        CHECK(events<no::NoEffectEvent>(host).empty());
        CHECK(host.physical_position().signed_units == side);
        return;
    }
    if (fills.size() == 1) std::printf("  %s: the trail never traded\n", scenario);
    REQUIRE(fills.size() == 2);
    CHECK(fills[1].handle() == trail && fills[1].terminal && fills[1].interval_index() == 2);
    CHECK(fills[1].closed_units == 1 && fills[1].resolved_price == 100 + 5 * side);
    CHECK(events<no::NoEffectEvent>(host).empty() && events<no::CancelledEvent>(host).empty());
    CHECK(host.physical_position().signed_units == 0);
}

// Alone the trail ends at the next price too. The entry sent one bar later keeps
// its lot through the same rise and fall.
void trail_alone(double side) {
    Host host;
    no::RequestHandle trail;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            trail = put(h, trailing(side));
        } else if (h.calculations == 2) {
            CHECK(!h.native_working_request(trail));
            put(h, tx(side, "entry"));
        }
    };
    play(host, NativeCloseExecution::NextEligiblePoint, {100, 100, 100, 100 + 7 * side, 100});
    const auto none = events<no::NoEffectEvent>(host);
    REQUIRE(none.size() == 1);
    CHECK(none[0].definition->handle == trail);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 1);
    CHECK(host.physical_position().signed_units == side);
}

// The machine alone. Without a lot, and without an order that could open one, a call
// for an exit on each lot covers nothing. A trail that is one order for all its lots
// waits, with no side yet, and meets the lot that opens later: start 103, best price
// 107, two points behind it 105.
void machine_keeps_a_call_that_waits(double side) {
    using namespace pineforge::order_machine;
    struct Book : Machine {
        Book() : Machine({1, 1}) { start_calculation(100); }
        using Machine::place_price;
    } machine;
    const double start = 100 + 3 * side;
    machine.protect({{"trail", "trail"}, {}, pineforge::QuantityIntent::all(),
                     {{Price::Trail, start, false, 2}}});
    CHECK(machine.cover().empty());
    machine.place_price({"trail", "trail"}, Side::Sell, {Price::Trail, start, 2}, 0, Scope{}, true);
    REQUIRE(machine.orders().size() == 1);
    CHECK(!machine.orders().front().has_side());
    machine.place(machine.quote({"entry", "entry"}, side > 0 ? Side::Buy : Side::Sell, 1, {}));
    REQUIRE(machine.jump(100).size() == 1);
    CHECK(machine.point(100 + 7 * side).empty());
    const auto fills = machine.point(100 + 5 * side);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].terms.key == "trail" && fills[0].steps == 1 && fills[0].opened == 0);
    CHECK(fills[0].price == 100 + 5 * side);
    CHECK(machine.lots().empty() && machine.orders().empty());
}
} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const auto row = [side](const std::string& name, const std::function<void()>& body) {
            const std::string label = (side > 0 ? "long, " : "short, ") + name;
            test(label.c_str(), body);
        };
        for (const bool next_open : {false, true}) {
            const auto mode = next_open ? NativeCloseExecution::NextEligiblePoint
                                        : NativeCloseExecution::AfterCalculation;
            const std::string when = next_open ? "the entry trades at the next open"
                                               : "the entry trades at the close";
            row("a trail first, " + when, [=] { trail_then_entry(side, mode, Peers::None); });
            row("a trail first in a cancel group, " + when,
                [=] { trail_then_entry(side, mode, Peers::Cancel); });
            row("a trail first in a reduce group, " + when,
                [=] { trail_then_entry(side, mode, Peers::Reduce); });
        }
        row("a trail with nothing to wait for ends", [=] { trail_alone(side); });
        row("the machine keeps a call that waits", [=] { machine_keeps_a_call_that_waits(side); });
    }
    return failures ? 1 : 0;
}
