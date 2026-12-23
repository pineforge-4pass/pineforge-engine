// SPDX-License-Identifier: Apache-2.0
// A close can ask for a share of what is held, or for a share of what the other
// closes leave. These rows say which closes count there, and what a share of
// less than one step does.
//
// docs/pages/native-engine.md: "ScopeClaim::NetOfSiblings first subtracts the
// units already claimed by the live sibling reduces bound to the same scope",
// and "a fraction that does not buy one whole step is TermsUnresolved".
// In version 1.16.0 every other reduce takes the units it names, sent before the
// share or behind it. A share that still waits names none, and a close of
// everything or a trail on an order that names units is no reduce. A product a
// last bit short of a whole step is that step.
//
// The same page: "The share of a scope fixed at the call is the exact number asked
// for", so shares that add up to everything leave nothing. In version 1.16.0 no
// share was cut without a declared step, and there `a - a / 2 - a / 2` is zero.
//
// The position is opened at 100. A level is a distance from there towards a
// gain, so a short position is the mirror of a long one.
//
// Red before: a close of everything, a waiting share and a trail that names units
// took units as well, a close sent behind the share took none, a share was at
// least one step, and a product a last bit short of a step lost that step. Each
// share of the scope of the call was cut by itself, so halves and thirds left a unit.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

constexpr auto gross = no::ScopeClaim::Gross;
constexpr auto net = no::ScopeClaim::NetOfSiblings;
constexpr auto of_the_call = no::ScopeBasis::AtAcceptance;

no::Request share(double fraction, no::ScopeClaim claim, no::ScopeBasis basis = no::ScopeBasis::AtMatch) {
    return {no::Reduce{no::ScopeFraction{fraction, claim, basis}}, "share", ""};
}

// The units of each fill are taken off the others of the group.
no::Request grouped(no::Request request, std::int64_t cohort) {
    request.group = no::Member{7, cohort, no::GroupEffect::Reduce};
    return request;
}

// Above zero a limit, below zero a stop, at zero a market order.
struct Close { no::Request request; double level; };
struct Fill { double units, level; };
struct Row {
    const char* name;
    double held;
    std::optional<double> step;
    bool falls;                 // at once; otherwise the price rises first
    std::vector<Close> closes;  // sent by one calculation at 100, in this order
    std::vector<Fill> fills;
    int refused;                // closes that get no units at their fill
};

void play(const Row& row, double side) {
    const auto at = [&](double level) { return 100 + side * level; };
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side * row.held));
        if (h.calculations != 2) return;
        for (const auto& close : row.closes) {
            auto request = close.request;
            if (close.level > 0) request.trigger = no::Limit{at(close.level)};
            if (close.level < 0) request.trigger = no::Stop{at(close.level)};
            put(h, request);
        }
    };
    auto setup = spec("share-of-a-position");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.quantity_grid = row.step;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);

    // Two bars stand still: the position opens with the second, and its closes
    // are sent at the end of it. Every later bar goes straight to its close.
    std::vector<double> way{0, 0, 0};
    if (!row.falls) way.push_back(6);
    way.push_back(-6);
    std::vector<Bar> bars;
    for (std::size_t i = 1; i < way.size(); ++i) {
        const double from = at(way[i - 1]), to = at(way[i]);
        bars.push_back({from, std::max(from, to), std::min(from, to), to, 1,
                        T + static_cast<std::int64_t>(bars.size()) * 60000});
    }
    host.run(bars.data(), static_cast<int>(bars.size()));
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == row.fills.size() + 1);  // the first one opens
    double left = row.held;
    for (std::size_t i = 0; i < row.fills.size(); ++i) {
        near(fills[i + 1].closed_units, row.fills[i].units);
        near(fills[i + 1].resolved_price, at(row.fills[i].level));
        left -= row.fills[i].units;
    }
    near(host.physical_position().signed_units, side * left);
    const auto refused = events<no::MatchRejectedEvent>(host);
    CHECK(static_cast<int>(refused.size()) == row.refused);
    for (const auto& event : refused) CHECK(event.reason == no::MatchRejectReason::TermsUnresolved);
}

// Ten are held. A trail on an order for four units leaves them all to the share,
// so half of the rest is five. Its distance is out of reach. The trail that closes the
// other side stands here as well, for it waits for no lot, and so does an order far away.
void beside_a_trail(double side, double units) {
    const auto at = [&](double level) { return 100 + side * level; };
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side * 10));
        if (h.calculations != 2) return;
        auto far = tx(side, "far"), trail = tx(side * units, "trail"), half = share(0.5, net);
        far.trigger = no::Stop{at(50)};
        trail.trigger = no::Trail{20};
        half.trigger = no::Limit{at(2)};
        for (const auto& request : {far, trail, half}) put(h, request);
    };
    auto setup = spec("share-beside-a-trail");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, at(2)});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    near(fills[1].closed_units, 5);
    near(fills[1].resolved_price, at(2));
    near(host.physical_position().signed_units, side * 5);
}

// The same page: "The frozen basis sizes the claim only; the live exposure still bounds what
// actually closes." An order at market that was sent first leaves one of three units. The share
// of the call has asked for three. It gets one and lacks two, as a close that names three does.
//
// Red before: its receipt said that it had asked for one unit and lacked nothing.
void asks_for_what_was_held(double side, const no::Request& close) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side * 3));
        if (h.calculations != 2) return;
        put(h, reduce(2));
        put(h, close);
    };
    auto setup = spec("share-of-what-was-held");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100, 100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    const auto units = [](const no::RemainingProjection& left) {
        return std::get<no::RemainingProjectionUnits>(left).q;
    };
    const auto& last = fills[2];
    CHECK(last.closed_units == 1 && last.terminal);
    CHECK(units(last.remaining_before) == 3 && units(last.remaining_after) == 2);
    CHECK(last.terminal_reason == no::AppliedTerminalReason::TargetExhausted);
    near(host.physical_position().signed_units, 0);
}

}  // namespace

int main() {
    const Row rows[] = {
        {"half of one unit", 1, 1.0, false, {{share(0.5, gross), 0}}, {}, 1},
        {"a quarter of three units", 3, 1.0, false, {{share(0.25, gross), 0}}, {}, 1},
        // (10 - 9) / 2 is half a step.
        {"half of the one unit that nine leave", 10, 1.0, false,
         {{reduce(9), 4}, {share(0.5, net), 2}}, {{9, 4}}, 1},
        {"a stop for everything, then half of the rest", 10, 1.0, false,
         {{flat(), -5}, {share(0.5, net), 5}}, {{5, 5}, {5, -5}}, 0},
        {"half of the rest, then a stop for everything", 10, 1.0, false,
         {{share(0.5, net), 5}, {flat(), -5}}, {{5, 5}, {5, -5}}, 0},
        {"half of the rest, then a stop for all of the rest", 10, 1.0, true,
         {{share(0.5, net), 5}, {share(1, net), -5}}, {{10, -5}}, 0},
        // 10 / 2 = 5, then 5 / 2 = 2.5.
        {"two halves of the rest, the farther one first", 10, {}, false,
         {{share(0.5, net), 4}, {share(0.5, net), 2}}, {{5, 2}, {2.5, 4}}, 0},
        // (10 - 4) / 2 = 3, whichever is sent first and whenever ten is measured.
        {"half of the rest, then four units", 10, {}, false,
         {{share(0.5, net), 2}, {reduce(4), 4}}, {{3, 2}, {4, 4}}, 0},
        {"half of the rest of the call, then four units", 10, {}, false,
         {{share(0.5, net, of_the_call), 2}, {reduce(4), 4}}, {{3, 2}, {4, 4}}, 0},
        {"four units, then half of the rest", 10, {}, false,
         {{reduce(4), 4}, {share(0.5, net), 2}}, {{3, 2}, {4, 4}}, 0},
        // 100 * 0.29 is 28.999999999999996, and 0.6 / 3 is 0.19999999999999998.
        {"29 of 100 units", 100, 1.0, false, {{share(0.29, gross), 0}}, {{29, 0}}, 0},
        {"a third of six tenths", 0.6, 0.1, false, {{share(1.0 / 3, gross), 0}}, {{0.2, 0}}, 0},
        {"a third of six tenths, no step", 0.6, {}, false, {{share(1.0 / 3, gross), 0}}, {{0.2, 0}}, 0},
        // Each half is 50,000,000.5 units of 0.00000001. The first goes up to the next
        // whole unit, and the other has half a unit less than it asks for.
        {"two halves of an odd count, the scope of the call", 1.00000001, {}, false,
         {{share(0.5, gross, of_the_call), 2}, {share(0.5, gross, of_the_call), 4}},
         {{0.50000001, 2}, {0.5, 4}}, 0},
        {"two halves of an odd count, the rest of the call", 1.00000001, {}, false,
         {{share(0.5, net, of_the_call), 2}, {share(0.5, net, of_the_call), 4}},
         {{0.50000001, 2}, {0.5, 4}}, 0},
        // Each third is 333,333,333 units and a third of one. The first two go up to
        // 333,333,334, and the last takes the 333,333,332 that stay.
        {"three thirds of ten, the scope of the call", 10, {}, false,
         {{share(1.0 / 3, gross, of_the_call), 2}, {share(1.0 / 3, gross, of_the_call), 3},
          {share(1.0 / 3, gross, of_the_call), 4}},
         {{3.33333334, 2}, {3.33333334, 3}, {3.33333332, 4}}, 0},
        // A declared step cuts every size, and what the cuts leave stays.
        {"three thirds of ten steps, the scope of the call", 10, 1.0, false,
         {{share(1.0 / 3, gross, of_the_call), 2}, {share(1.0 / 3, gross, of_the_call), 3},
          {share(1.0 / 3, gross, of_the_call), 4}},
         {{3, 2}, {3, 3}, {3, 4}}, 0},
        // At their fills: 50,000,000.5 units, then half of the 50,000,001 left, 25,000,000.5.
        {"two halves of an odd count, each at its fill", 1.00000001, {}, false,
         {{share(0.5, gross), 2}, {share(0.5, gross), 4}}, {{0.5, 2}, {0.25, 4}}, 0},
        // The target closes four, and the group takes these four off the ten of the call. So the
        // stop has the six that are held. Red before: they were taken off these six again.
        {"a target for four of ten, a stop for all of the call, in one group", 10, {}, false,
         {{grouped(reduce(4), 1), 5}, {grouped(share(1, gross, of_the_call), 2), -5}},
         {{4, 5}, {6, -5}}, 0},
        {"a target for two of three, a stop for all of the call, in one group", 3, 1.0, false,
         {{grouped(reduce(2), 1), 5}, {grouped(share(1, gross, of_the_call), 2), -5}},
         {{2, 5}, {1, -5}}, 0},
    };
    for (const auto& row : rows)
        for (const double side : {1.0, -1.0}) {
            const auto name = std::string(row.name) + (side > 0 ? ", long" : ", short");
            test(name.c_str(), [&] { play(row, side); });
        }
    for (const double side : {1.0, -1.0}) {
        const std::string way = side > 0 ? ", long" : ", short";
        test(("half of the rest beside a trail for four units" + way).c_str(),
             [=] { beside_a_trail(side, -4); });
        test(("half of the rest beside a trail for the other side" + way).c_str(),
             [=] { beside_a_trail(side, 4); });
        test(("a share of the call that is more than is left" + way).c_str(),
             [=] { asks_for_what_was_held(side, share(1, gross, of_the_call)); });
        test(("three units named where one is left" + way).c_str(),
             [=] { asks_for_what_was_held(side, reduce(3)); });
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
