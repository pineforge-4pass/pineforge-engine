// SPDX-License-Identifier: Apache-2.0
// A child that moves and keeps its handle trades like any order that moved
// (native_order.hpp, ReplaceOptions: "Everything else is the replace"). Either
// child can move while it waits for the entry or after the entry has filled.
//
// Every row runs as a long and as its mirror image about 100.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace r4_test;

enum class Kind { Limit, Stop, Trail };
enum class Path { Walk, Gap, Away };
enum class Sent { First, Second };
enum class Move { Waiting, Armed };

// Each bar walks from its first price to its second, given as distances from
// 100. A plus is in favour of the position.
void play(Host& host, double side, const std::vector<std::pair<double, double>>& path) {
    auto setup = spec("moved-leg");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& [from, to] : path) {
        const double open = 100 + from * side, close = 100 + to * side;
        bars.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                        T + int64_t(bars.size()) * 60000});
    }
    host.run(bars.data(), int(bars.size()));
    completed(host);
}

// One unit is bought at 100. Its limit at 104 and its stop at 96 share a group,
// and each closes the one unit, as "everything" or as a number. The chosen
// leg moves one point farther from the entry, from four points away to five.
//   The limit at 105 sells at 105 on the way up, and at 107 where a bar opens.
//   The stop at 95 sells at 95 on the way down, and at 93 where a bar opens.
//   The trail starts at 104 in place of 103 and stays three points behind the
//   best price in place of two. That is 107, so it sells at 107 - 3 = 104.
//   On the way to the other one that one sells, at 96 or at 104.
// Whichever trades, its fill ends the other through the group. Version 1.16.0
// prints the same for the limit and the stop. In a reduce group an order for
// everything "has no units to lose" (docs/pages/native-engine.md), but that fill
// closes the unit it was to close, and that ends it too.
void moved_leg(double side, Kind kind, Path path, no::GroupEffect effect, bool all,
               Sent sent, Move when) {
    Host host;
    no::RequestHandle entry, moved, other;
    std::uint64_t replaced = 0;
    const auto at = [side](double distance) { return 100 + distance * side; };
    const auto leg = [&](const char* label, no::Trigger trigger, std::int64_t member) {
        auto request = all ? flat(label) : reduce(1, label);
        request.trigger = std::move(trigger);
        request.group = no::Member{1, member, effect};
        return request;
    };
    const auto price = [&](bool after) {
        no::Trigger trigger = no::Limit{at(after ? 5 : 4)};
        if (kind == Kind::Stop) trigger = no::Stop{at(after ? -5 : -4)};
        if (kind == Kind::Trail) trigger = no::Trail{after ? 3.0 : 2.0, at(after ? 4 : 3)};
        return trigger;
    };
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            entry = put(h, tx(side, "entry"));
            auto chosen = leg("moved", price(false), 1);
            chosen.owner = no::WaitForApplied{entry};
            no::Trigger beside = no::Stop{at(-4)};
            if (kind == Kind::Stop) beside = no::Limit{at(4)};
            auto sibling = leg("other", beside, 2);
            sibling.owner = no::WaitForApplied{entry};
            if (sent == Sent::First) moved = put(h, chosen);
            other = put(h, sibling);
            if (sent == Sent::Second) moved = put(h, chosen);
        }
        // The entry sent at the first close fills at the second bar's open.
        if (h.calculations == (when == Move::Waiting ? 1 : 2)) {
            auto request = leg("moved", price(true), 1);
            if (when == Move::Waiting) request.owner = no::WaitForApplied{entry};
            else request.owner = no::BindOpening{entry, h.cycle()};
            no::ReplaceOptions options;
            options.keep_handle = true;
            const auto result = h.replace(moved, request, options);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            CHECK(*result.successor == moved);
            replaced = result.event_ordinal;
        }
    };
    const double way = (kind == Kind::Stop) == (path == Path::Away) ? 7 : -7;
    if (kind == Kind::Trail) play(host, side, {{0, 0}, {0, 0}, {0, 7}, {7, 0}});
    else if (path == Path::Gap) {
        // Touch the old level first. A jump straight past both prices would
        // fill even an unmoved order at the same opening seven points away.
        const double old = kind == Kind::Stop ? -4 : 4;
        play(host, side, {{0, 0}, {0, 0}, {0, old}, {way, way}});
    } else {
        play(host, side, {{0, 0}, {0, 0}, {0, way}});
    }

    double reached = path == Path::Gap ? 7 : kind == Kind::Trail ? 4 : 5;
    if (path == Path::Away) reached = 4;
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (fills.size() == 1) std::printf("  %s: no leg traded\n", scenario);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].handle() == entry && fills[0].resolved_price == 100);
    CHECK(fills[0].opened_units == side);
    REQUIRE(replaced != 0);
    if (when == Move::Waiting) CHECK(replaced < fills[0].ordinal);
    else CHECK(fills[0].ordinal < replaced);
    CHECK(replaced < fills[1].ordinal);
    const auto& winner = path == Path::Away ? other : moved;
    CHECK(fills[1].handle() == winner && fills[1].terminal && fills[1].closed_units == 1);
    CHECK(fills[1].resolved_price == at(kind != Kind::Trail && way < 0 ? -reached : reached));
    const auto gone = events<no::CancelledEvent>(host);
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].handle() == (path == Path::Away ? moved : other));
    // expectation corrected: OwnerGone -> Group for everything in a reduce group,
    // because "Group comes first: the fill of another member ended it, also by taking
    // its lots" (include/pineforge/native_order.hpp), as in version 1.16.0.
    CHECK(gone[0].reason == no::CancelReason::Group);
    CHECK(gone[0].cause && gone[0].cause->ordinal == fills[1].ordinal);
    CHECK(host.physical_position().signed_units == 0);
}
} // namespace

int main() {
    const std::pair<Kind, const char*> kinds[] = {
        {Kind::Limit, "limit"}, {Kind::Stop, "stop"}, {Kind::Trail, "trail"}};
    const std::pair<Path, const char*> paths[] = {
        {Path::Walk, "reached on the way"}, {Path::Gap, "jumped over"},
        {Path::Away, "the other one reached"}};
    const std::pair<Sent, Move> moves[] = {
        {Sent::First, Move::Armed}, {Sent::Second, Move::Armed},
        {Sent::First, Move::Waiting}, {Sent::Second, Move::Waiting}};
    for (const double side : {1., -1.}) {
        for (const auto effect : {no::GroupEffect::Cancel, no::GroupEffect::Reduce}) {
            const std::string group = effect == no::GroupEffect::Cancel ? "cancel" : "reduce";
            for (const bool all : {true, false}) {
                const std::string mode = (side > 0 ? "long, " : "short, ") + group
                    + (all ? " group, everything, " : " group, one unit, ");
                for (const auto& [kind, name] : kinds) {
                    for (const auto& [path, how] : paths) {
                        if (kind == Kind::Trail && (path != Path::Walk || !all)) continue;
                        for (const auto& [sent, when] : moves) {
                            if ((kind == Kind::Trail || path == Path::Away)
                                && (sent != Sent::First || when != Move::Armed)) continue;
                            const std::string label = mode + name
                                + (sent == Sent::First ? " sent first, " : " sent second, ")
                                + (when == Move::Waiting ? "moved before " : "moved after ")
                                + "entry, " + how;
                            test(label.c_str(), [=, kind = kind, path = path,
                                                 sent = sent, when = when] {
                                moved_leg(side, kind, path, effect, all, sent, when);
                            });
                        }
                    }
                }
            }
        }
    }
    return failures ? 1 : 0;
}
