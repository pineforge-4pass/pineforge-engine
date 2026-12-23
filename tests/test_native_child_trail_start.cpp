// SPDX-License-Identifier: Apache-2.0
// "A trail without an `arm_price` that waits for the order that opens, as a child
// does, starts at the price at which that order trades, whatever price the fill
// books and under either first match." (docs/pages/native-engine.md)
//
// The trail sells three points behind its best price. What an entry pays beside
// its price moves what it books and never where the trail starts, so every row is
// played without slippage, with one tick of it, with two, with a whole point, and
// by a host that books its entry a point worse itself. It is played with the
// trail as a child under both first matches, where version 1.16.0 gives the same
// values, and with the same trail sent alone, right behind the entry and from the
// notice of its fill. Sent alone behind an entry at a price it finds nothing at the
// opening and ends there.
//
// Distances count from 100 in favour of the position: -1 is 99 beside a long
// position and 101 beside a short one. Every row runs as both.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

enum class Entry { Market, Limit, Stop };
enum class Sent { Child, ChildAfterPrint, Alone, FromTheNotice };

struct Path { double open, best, worst, close; };
constexpr Path still{0, 0, 0, 0};

struct Row {
    const char* name;
    Entry entry;
    double level;           // of the limit or the stop
    std::vector<Path> bars; // from the one whose calculation sends the first order
    double traded;          // the price the entry trades at
    double start, best;     // of the trail, the best at its exit
    int exit;               // bars between the entry and the exit
    double before = 0;      // a unit held before the entry, or -1 on the other side
    NativeCloseExecution closing = NativeCloseExecution::NextEligiblePoint;
};

const Row rows[] = {
    {"at an opening, then only down", Entry::Market, 0,
     {still, {0, 0, -1, -1}, {-1, -1, -2.5, -2.5}, {-2.5, -2.5, -5, -5}}, 0, 0, 0, 2},
    {"at an opening, then up first", Entry::Market, 0, {still, {0, 2, 0, 2}, {2, 2, -5, -5}}, 0, 0, 2, 1},
    {"at an opening, down in the same bar", Entry::Market, 0, {still, {0, 0, -8, -8}}, 0, 0, 0, 0},
    {"at a limit on the way, which goes on", Entry::Limit, -2, {still, {0, 0, -8, -8}}, -2, -2, -2, 0},
    // A point of slippage books 2 here, and the price turns at 1.5.
    {"at a stop on the way", Entry::Stop, 1, {still, {0, 1.5, 0, 1}, {1, 1, -3, -3}}, 1, 1, 1.5, 1},
    {"at a stop, up and down in the same bar", Entry::Stop, 2, {still, {0, 6, -8, -8}}, 2, 2, 6, 0},
    {"the entry turns a position", Entry::Market, 0,
     {still, still, {0, 0, -1, -1}, {-1, -1, -5, -5}}, 0, 0, 0, 1, -1},
    // It is one trail, so the unit from 0 goes with the one from -2.
    {"one trail for two units", Entry::Market, 0,
     {still, {0, 0, -2, -2}, {-2, -2, -3, -3}, {-3, -3, -8, -8}}, -2, -2, -2, 1, 1},
    // "In a run on bars no trail starts right after the calculation: one that waits
    // there starts at the next opening." The entry trades at the close of 5.
    {"right after the calculation", Entry::Market, 0, {{5, 5, 5, 5}, {4, 4, -8, -8}}, 5, 4, 4, 1, 0,
     NativeCloseExecution::AfterCalculation},
};

struct Cost { const char* name; int slippage; double own; };
const Cost costs[] = {{"no slippage", 0, 0}, {"one tick", 1, 0}, {"two ticks", 2, 0},
                      {"a point", 100, 0}, {"the host's own price", 0, 1}};

struct Trader : Host {
    Trader(double way, double worse) : side(way), own(worse) {}
    double side, own;
    no::RequestHandle entry, trail;

    double at(double distance) const { return 100 + side * distance; }
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (facts.target == entry) terms.resolved_price += side * own;
        return terms;
    }
};

void play(double side, const Row& row, const Cost& cost, Sent sent) {
    Trader host(side, cost.own);
    const int call = row.before != 0 ? 2 : 1; // the calculation that sends the entry
    std::optional<NativeTrailState> seen;
    const auto send_trail = [&](Host& h) {
        auto trail = flat("trail");
        trail.trigger = no::Trail{3};
        if (sent == Sent::Child || sent == Sent::ChildAfterPrint) {
            // The child closes what its entry opened, or the whole position.
            if (row.before <= 0) trail.intent = no::Reduce{no::OwnerOpenedUnits{}};
            trail.owner = no::WaitForApplied{host.entry, no::NativeArmVisibility::Working,
                sent == Sent::Child ? no::NativeArmFirstMatch::AtArmPrint
                                    : no::NativeArmFirstMatch::AfterArmPrint,
                row.before > 0 ? no::NativeArmScope::Book : no::NativeArmScope::OwnerLot};
        }
        host.trail = put(h, trail);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (sent == Sent::FromTheNotice && fill.handle() == host.entry) send_trail(h);
    };
    host.calculation = [&](Host& h) {
        if (h.calculations > call)
            if (const auto state = h.trail_state(host.trail); state && state->activated) seen = state;
        if (h.calculations < call) put(h, tx(side * row.before, "before"));
        if (h.calculations != call) return;
        auto entry = tx(row.before < 0 ? 2 * side : side, "entry");
        if (row.entry == Entry::Limit) entry.trigger = no::Limit{host.at(row.level)};
        if (row.entry == Entry::Stop) entry.trigger = no::Stop{host.at(row.level)};
        host.entry = put(h, entry);
        if (sent != Sent::FromTheNotice) send_trail(h);
    };
    auto setup = spec("child-trail-start");
    setup.close_execution = row.closing;
    setup.slippage_ticks = cost.slippage;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& path : row.bars)
        bars.push_back({host.at(path.open), std::max(host.at(path.best), host.at(path.worst)),
                        std::min(host.at(path.best), host.at(path.worst)), host.at(path.close), 1,
                        T + std::int64_t(bars.size()) * 60000});
    host.run(bars.data(), int(bars.size()));
    completed(host);

    const double slip = .01 * cost.slippage;
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (sent == Sent::Alone && row.entry != Entry::Market) {
        // expectation corrected: the trail closed the lot -> the lot stays, because "With
        // nothing held at that turn it ends with `NoEffectEvent`, whatever opens behind it"
        // (docs/pages/native-engine.md), as in version 1.16.0. Its turn is the opening.
        const auto none = events<no::NoEffectEvent>(host);
        REQUIRE(fills.size() == 1 && none.size() == 1);
        CHECK(fills[0].handle() == host.entry);
        CHECK(none[0].definition->handle == host.trail && none[0].ordinal < fills[0].ordinal);
        near(host.physical_position().signed_units, side);
        return;
    }
    const std::size_t first = row.before != 0;
    REQUIRE(fills.size() > first + 1);
    const auto& opened = fills[first];
    CHECK(opened.handle() == host.entry);
    // A limit never books worse than its own price.
    const double paid = row.entry == Entry::Limit ? 0 : slip + cost.own;
    near(opened.resolved_price, host.at(row.traded + paid));
    std::vector<double> starts;
    for (const auto& event : events<no::ActivatedEvent>(host))
        if (event.kind == no::ActivationKind::TrailArm) starts.push_back(event.reached_price);
    REQUIRE(starts.size() == 1);
    near(starts[0], host.at(row.start));
    if (seen) near(seen->best_price, host.at(row.best));
    double closed = 0;
    for (std::size_t i = first + 1; i < fills.size(); ++i) {
        CHECK(fills[i].handle() == host.trail);
        near(fills[i].resolved_price, host.at(row.best - 3 - slip));
        CHECK(fills[i].interval_index() == opened.interval_index() + row.exit);
        closed += fills[i].closed_units;
    }
    near(closed, row.before > 0 ? 2 : 1);
    near(host.physical_position().signed_units, 0);
}

} // namespace

int main() {
    for (const double side : {1., -1.})
        for (const auto& row : rows)
            for (const auto& cost : costs) {
                if (cost.own != 0 && row.entry == Entry::Limit) continue; // a limit bounds that price
                for (const auto sent :
                     {Sent::Child, Sent::ChildAfterPrint, Sent::Alone, Sent::FromTheNotice}) {
                    const std::string label = std::string(side > 0 ? "long, " : "short, ") + row.name
                        + ", " + cost.name
                        + (sent == Sent::Child ? ", a child" : sent == Sent::Alone ? ", sent alone"
                           : sent == Sent::FromTheNotice ? ", sent from the notice"
                                                         : ", a child behind the print");
                    test(label.c_str(), [&] { play(side, row, cost, sent); });
                }
            }
    std::printf("test_native_child_trail_start: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
