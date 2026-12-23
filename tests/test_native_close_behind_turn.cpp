// SPDX-License-Identifier: Apache-2.0
// "A close without an owner meets its lots at its first turn, at the first price
// after its call, whether that price has reached it or not. That is its own
// place: behind the orders sent before it, ahead of those sent behind it, market
// or not. With nothing held at that turn it ends with NoEffectEvent, whatever
// opens behind it." (docs/pages/native-engine.md) So a stop sent behind the
// market order that turns the position protects the new one, and a stop sent
// before it belongs to the old one. Every row runs from a long and as its mirror
// image.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;

namespace {

// What became of an order that did not trade.
enum class End { Works, Group, Gone, Empty, Refused, Other };

// Bars count from one, and bar 0 stands for any. Prices are offsets from 100
// and units count on the side of the first position, so a turn opens -1.
struct Trade { std::string label; int bar; double offset, closed, opened; };
struct Outcome {
    std::vector<Trade> trades;
    std::map<std::string, End> rest;
    double left = 0;
};
using Bars = std::vector<std::pair<double, double>>; // open and close

struct Program : Host {
    using Step = std::function<void(Program&, int)>;
    explicit Program(double way) : side(way) {}
    double side;
    int opens = 0;
    Step at_open;

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        ++opens;
        if (at_open) at_open(*this, opens);
    }
    double at(double offset) const { return 100 + side * offset; }
    no::RequestHandle send(no::Request request, const char* label, no::Trigger trigger = no::Market{},
                           no::Group group = no::NoGroup{}) {
        request.label = label;
        request.trigger = trigger;
        request.group = group;
        return put(*this, request);
    }
    no::RequestHandle trade(double units, const char* label, no::Trigger trigger = no::Market{}) {
        return send(tx(side * units), label, trigger);
    }
    no::RequestHandle turn(double units = 1, no::Trigger trigger = no::Market{}) {
        return send({no::ReverseTo{-side * units}, "", ""}, "turn", trigger);
    }
};

void play(double side, const Bars& path, const Outcome& expected, const Program::Step& calculation,
          const Program::Step& at_open = {}, std::optional<double> most = {},
          const std::function<void(Program&, const std::string&)>& notice = {},
          NativeCloseExecution closing = NativeCloseExecution::NextEligiblePoint) {
    Program program(side);
    program.calculation = [&](Host& h) { calculation(program, h.calculations); };
    program.at_open = at_open;
    if (notice) program.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        notice(program, fill.request().label);
    };
    auto setup = spec("close-behind-turn");
    setup.close_execution = closing;
    setup.max_abs_units = most;
    REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const auto& [open, close] : path) {
        const double from = program.at(open), to = program.at(close);
        bars.push_back({from, std::max(from, to), std::min(from, to), to, 1,
                        T + int64_t(bars.size()) * 60000});
    }
    program.run(bars.data(), int(bars.size()));
    completed(program);

    std::map<std::string, End> rest;
    std::vector<no::ExecutionAppliedEvent> fills;
    for (const auto& row : program.native_events(0)) {
        if (!row.command) continue;
        if (const auto* sent = std::get_if<no::AcceptedEvent>(&*row.command)) {
            rest[sent->request().label] = End::Works;
        } else if (const auto* gone = std::get_if<no::CancelledEvent>(&*row.command)) {
            rest[gone->request().label] = gone->reason == no::CancelReason::Group ? End::Group
                : gone->reason == no::CancelReason::OwnerGone ? End::Gone : End::Other;
        } else if (const auto* empty = std::get_if<no::NoEffectEvent>(&*row.command)) {
            rest[empty->request().label] = End::Empty;
        } else if (const auto* refused = std::get_if<no::MatchRejectedEvent>(&*row.command)) {
            rest[refused->request().label] = End::Refused;
        } else if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command)) {
            rest.erase(fill->request().label);
            fills.push_back(*fill);
        }
    }
    for (const auto& fill : fills)
        if (fills.size() != expected.trades.size())
            std::printf(" bar %d %s %g\n", fill.interval_index() + 1, fill.request().label.c_str(),
                        fill.resolved_price);
    REQUIRE(fills.size() == expected.trades.size());
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto& want = expected.trades[i];
        CHECK(fills[i].request().label == want.label);
        CHECK(!want.bar || fills[i].interval_index() == want.bar - 1);
        near(fills[i].resolved_price, program.at(want.offset));
        near(fills[i].closed_units, want.closed);
        near(fills[i].opened_units, side * want.opened);
    }
    CHECK(rest == expected.rest);
    near(program.physical_position().signed_units, side * expected.left);
}

no::Group member(std::int64_t cohort, no::GroupEffect effect = no::GroupEffect::Cancel) {
    return no::Member{7, cohort, effect};
}

const Trade entry{"entry", 2, 0, 0, 1}, turned{"turn", 3, 0, 1, -1};
// The third bar runs against the new position, for it, or for it and back.
const Bars against{{0, 0}, {0, 0}, {0, 6}, {6, 6}};
const Bars gain{{0, 0}, {0, 0}, {0, -6}, {-6, -6}};
const Bars back{{0, 0}, {0, 0}, {0, -6}, {-6, 6}};
const Bars later{{0, 0}, {0, 0}, {0, 0}, {0, 6}};

// One order turns the position at market. A stop at 4 and a limit at -4 close
// everything. The old position has already reached both prices.
enum class Closes { Stop, Limit, Group, Both };

void check_pair(double side, bool reverse, bool behind, bool whole, Closes closes, double end, bool wait) {
    const bool stop = closes != Closes::Limit, limit = closes != Closes::Stop;
    Outcome expected{{entry, turned}, {}, -1};
    if (behind) {
        const bool hit = end > 0 ? stop : limit;
        if (hit) {
            expected.trades.push_back({end > 0 ? "stop" : "limit", wait ? 4 : 3, end > 0 ? 4. : -4., 1, 0});
            expected.left = 0;
        }
        if (end > 0 ? limit : stop)
            expected.rest[end > 0 ? "limit" : "stop"] = !hit ? End::Works
                : closes == Closes::Group ? End::Group : End::Gone;
    } else {
        // Of the orders that a price has reached the one sent first trades
        // first, as in version 1.16.0. Here that is a close, and a second close
        // has its turn behind it and finds nothing. A ReverseTo then has nothing to
        // reverse, and a Transact opens both its units.
        // expectation corrected: the turn trades and the closes end -> the first
        // close trades, because a market order no longer goes ahead of it.
        // expectation corrected: the second close ends with the position -> without
        // effect, because nothing is held at its turn. The page says so above.
        expected.trades = {entry, {stop ? "stop" : "limit", 3, 0, 1, 0}};
        if (reverse) expected.rest["turn"] = End::Refused;
        else expected.trades.push_back({"turn", 3, 0, 0, -2});
        if (stop && limit) expected.rest["limit"] = closes == Closes::Group ? End::Group : End::Empty;
        expected.left = reverse ? 0 : -2;
    }
    const Bars path{{0, 0}, {0, 0}, {0, wait ? 0 : end}, {wait ? 0 : end, end}};
    play(side, path, expected, [&](Program& p, int bar) {
        if (bar == 1) p.trade(1, "entry");
        if (bar != 2) return;
        const auto turn = [&] {
            if (reverse) p.turn();
            else p.trade(-2, "turn");
        };
        const auto close = whole ? flat() : reduce(1);
        const auto group = [&](std::int64_t cohort) {
            return closes == Closes::Group ? member(cohort) : no::Group{no::NoGroup{}};
        };
        if (behind) turn();
        if (stop) p.send(close, "stop", no::Stop{p.at(4)}, group(1));
        if (limit) p.send(close, "limit", no::Limit{p.at(-4)}, group(2));
        if (!behind) turn();
    });
}

void check_pairs(double side) {
    for (const bool reverse : {true, false})
        for (const bool behind : {true, false})
            for (const bool whole : {true, false})
                for (const auto closes : {Closes::Stop, Closes::Limit, Closes::Group, Closes::Both})
                    for (const double end : {6., -6.})
                        for (const bool wait : {false, true}) {
                            const std::string name = std::string(side > 0 ? "long, " : "short, ")
                                + (reverse ? "ReverseTo, " : "Transact, ") + (behind ? "behind, " : "before, ")
                                + (whole ? "all, " : "one, ")
                                + (closes == Closes::Stop ? "stop, " : closes == Closes::Limit ? "limit, "
                                   : closes == Closes::Group ? "cancel group, " : "no group, ")
                                + (end > 0 ? "against it" : "for it") + (wait ? " a bar later" : " at once");
                            test(name.c_str(), [&] {
                                check_pair(side, reverse, behind, whole, closes, end, wait);
                            });
                        }
}

// The second calculation turns the position and sends one close behind.
void check_close(double side, const Bars& path, double held, no::Request close,
                 const std::function<no::Trigger(const Program&)>& trigger, const Trade& closed) {
    const Trade opening{"entry", 2, 0, 0, held}, turn{"turn", 3, 0, held, -held};
    play(side, path, {{opening, turn, closed}, {}, closed.closed - held}, [&](Program& p, int bar) {
        if (bar == 1) p.trade(held, "entry");
        if (bar != 2) return;
        p.turn(held);
        p.send(close, "close", trigger(p));
    });
}

void check_kinds(double side, const std::string& label) {
    test((label + "stop-limit, the price comes back").c_str(), [&] {
        check_close(side, {{0, 0}, {0, 0}, {0, 6}, {6, 2}}, 1, flat(),
                    [](const Program& p) { return no::StopLimit{p.at(4), p.at(3)}; }, {"close", 4, 3, 1, 0});
    });
    test((label + "stop-limit, limit beyond its stop").c_str(), [&] {
        check_close(side, against, 1, flat(),
                    [](const Program& p) { return no::StopLimit{p.at(4), p.at(5)}; }, {"close", 3, 4, 1, 0});
    });
    test((label + "trail").c_str(), [&] {
        check_close(side, back, 1, flat(),
                    [](const Program& p) { return no::Trail{1, p.at(-3)}; }, {"close", 4, -5, 1, 0});
    });
    const auto stop = [](const Program& p) { return no::Stop{p.at(4)}; };
    test((label + "one unit of two").c_str(), [&] {
        check_close(side, against, 2, reduce(1), stop, {"close", 3, 4, 1, 0});
    });
    test((label + "half of two").c_str(), [&] {
        check_close(side, against, 2, {no::Reduce{no::ScopeFraction{0.5}}, "", ""}, stop, {"close", 3, 4, 1, 0});
    });
}

// A stop or a limit that names its lots has its side from the call (docs/order-machine.md)
// and waits for no turn. Behind the order that turns the position it ends with the last of
// those lots. The price then passes both levels, and the new position stays. Version 1.16.0
// does the same.
void check_named(double side, const std::string& label) {
    test((label + "closes that name the old lots").c_str(), [&] {
        std::vector<no::RequestHandle> lots;
        play(side, back,
             {{entry, {"more", 2, 0, 0, 1}, {"turn", 3, 0, 2, -1}}, {{"first", End::Gone}, {"both", End::Gone}}, -1},
             [&lots](Program& p, int bar) {
                 if (bar == 1) lots = {p.trade(1, "entry"), p.trade(1, "more")};
                 if (bar != 2) return;
                 p.turn();
                 auto first = reduce(1), both = reduce(2);
                 first.owner = no::BindOpening{lots[0], p.cycle()};
                 both.owner = no::BindOpenings{lots, p.cycle(), {}};
                 p.send(first, "first", no::Stop{p.at(-5)});
                 p.send(both, "both", no::Limit{p.at(5)});
             });
    });
}

// The order that turns waits at a price itself.
void check_priced_turn(double side, const std::string& label) {
    const auto pair = [](no::Trigger (*turn)(const Program&), double units, double stop) {
        return [=](Program& p, int bar) {
            if (bar == 1) p.trade(1, "entry");
            if (bar != 2) return;
            p.turn(units, turn(p));
            p.send(flat(), "stop", no::Stop{p.at(stop)});
        };
    };
    test((label + "turn by a stop the open reaches").c_str(), [&] {
        play(side, {{0, 0}, {0, 0}, {-2, 6}, {6, 6}},
             {{entry, {"turn", 3, -2, 1, -1}, {"stop", 3, 4, 1, 0}}, {}, 0},
             pair([](const Program& p) -> no::Trigger { return no::Stop{p.at(-1)}; }, 1, 4));
    });
    // The old position reaches the stop too, but the turn was sent first.
    test((label + "turn by a limit the open reaches").c_str(), [&] {
        play(side, {{0, 0}, {0, 0}, {6, 12}, {12, 12}},
             {{entry, {"turn", 3, 6, 1, -1}, {"stop", 3, 10, 1, 0}}, {}, 0},
             pair([](const Program& p) -> no::Trigger { return no::Limit{p.at(5)}; }, 1, 10));
    });
    test((label + "turn by a limit, refused").c_str(), [&] {
        play(side, {{0, 0}, {0, 0}, {6, 12}, {12, 12}},
             {{entry, {"stop", 3, 6, 1, 0}}, {{"turn", End::Refused}}, 0},
             pair([](const Program& p) -> no::Trigger { return no::Limit{p.at(5)}; }, 2, 10), {}, 1);
    });
    // The open does not reach the turn. The stop's own place comes while the
    // old position is held, whose stop at 4 is reached at once.
    test((label + "turn by a stop inside the bar").c_str(), [&] {
        play(side, back, {{entry, {"stop", 3, 0, 1, 0}}, {{"turn", End::Refused}}, 0},
             pair([](const Program& p) -> no::Trigger { return no::Stop{p.at(-3)}; }, 1, 4));
    });
    // Among orders at a price the place decides. A stop sent before the turn
    // meets the old position and ends with it.
    test((label + "stop before a turn that the open reaches").c_str(), [&] {
        play(side, {{0, 0}, {0, 0}, {-2, 6}, {6, 6}},
             {{entry, {"turn", 3, -2, 1, -1}}, {{"stop", End::Gone}}, -1}, [](Program& p, int bar) {
                 if (bar == 1) p.trade(1, "entry");
                 if (bar != 2) return;
                 p.send(flat(), "stop", no::Stop{p.at(-5)});
                 p.turn(1, no::Stop{p.at(-1)});
             });
    });
}

// A run can also trade right after a calculation, at the bar's own close. "Only
// market orders trade" there (the page), so a turn at market goes before the stop
// in either order.
void check_after_calculation(double side, const std::string& label) {
    const Trade opening{"entry", 0, 0, 0, 1};
    const auto row = [&](const char* name, const Bars& path, const Outcome& expected,
                         const std::function<void(Program&)>& pair) {
        test((label + name).c_str(), [&] {
            play(side, path, expected, [&](Program& p, int bar) {
                if (bar == 1) p.trade(1, "entry");
                if (bar == 2) pair(p);
            }, {}, {}, {}, NativeCloseExecution::AfterCalculation);
        });
    };
    for (const bool behind : {true, false})
        row(behind ? "right after the calculation, turn at market"
                   : "right after the calculation, stop before the turn at market", against,
            {{opening, {"turn", 0, 0, 1, -1}, {"stop", 3, 4, 1, 0}}, {}, 0}, [behind](Program& p) {
                if (behind) p.turn();
                p.send(flat(), "stop", no::Stop{p.at(4)});
                if (!behind) p.turn();
            });
    // The close at 6 has reached the limit, and the turn has the next opening.
    // expectation corrected: the turn in any bar -> in bar 3, as in version 1.16.0.
    row("right after the calculation, turn by a limit", {{0, 0}, {0, 6}, {6, 12}},
        {{opening, {"turn", 3, 6, 1, -1}, {"stop", 3, 10, 1, 0}}, {}, 0}, [](Program& p) {
            p.turn(1, no::Limit{p.at(5)});
            p.send(flat(), "stop", no::Stop{p.at(10)});
        });
}

// The turn wants two units where the run allows one. The old position is
// what it leaves behind, and the stop covers that on its own side.
void check_refused(double side, const std::string& label) {
    const auto pair = [](double stop) {
        return [=](Program& p, int bar) {
            if (bar == 1) p.trade(1, "entry");
            if (bar != 2) return;
            p.turn(2);
            p.send(flat(), "stop", no::Stop{p.at(stop)});
        };
    };
    test((label + "refused turn, stop ahead").c_str(), [&] {
        play(side, gain, {{entry, {"stop", 3, -5, 1, 0}}, {{"turn", End::Refused}}, 0}, pair(-5), {}, 1);
    });
    test((label + "refused turn, stop already reached").c_str(), [&] {
        play(side, against, {{entry, {"stop", 3, 0, 1, 0}}, {{"turn", End::Refused}}, 0}, pair(4), {}, 1);
    });
}

// Market orders sent before the stop leave nothing. "With nothing held at that
// turn it ends with NoEffectEvent, whatever opens behind it."
// (docs/pages/native-engine.md) A stop sent before them had the position and
// ends with it.
void check_flat(double side, const std::string& label) {
    const Trade out{"out", 3, 0, 1, 0};
    test((label + "close, then open the other side").c_str(), [&] {
        play(side, against, {{entry, out, {"turn", 3, 0, 0, -1}, {"stop", 3, 4, 1, 0}}, {}, 0},
             [](Program& p, int bar) {
                 if (bar == 1) p.trade(1, "entry");
                 if (bar != 2) return;
                 p.send(flat(), "out");
                 p.trade(-1, "turn");
                 p.send(flat(), "stop", no::Stop{p.at(4)});
             });
    });
    for (const bool behind : {true, false})
        test((label + "nothing to come, stop " + (behind ? "behind" : "before")).c_str(), [&] {
            const Outcome expected{{entry, out, {"again", 4, 0, 0, 1}},
                                   {{"stop", behind ? End::Empty : End::Gone}}, 1};
            play(side, {{0, 0}, {0, 0}, {0, 0}, {0, -6}}, expected, [behind](Program& p, int bar) {
                if (bar == 1) p.trade(1, "entry");
                if (bar == 3) p.trade(1, "again");
                if (bar != 2) return;
                if (behind) p.send(flat(), "out");
                p.send(flat(), "stop", no::Stop{p.at(-5)});
                if (!behind) p.send(flat(), "out");
            });
        });
    for (const bool market : {true, false})
        test((label + (market ? "market opening to come" : "priced opening to come")).c_str(), [&] {
            // expectation corrected: the stop closes the lot of "again" at -5 -> it
            // ends without effect and the lot stays, because nothing is held at its
            // turn. The page says so above, and version 1.16.0 did it.
            const Bars path = market ? gain : Bars{{0, 0}, {0, 0}, {0, 6}, {6, -6}};
            play(side, path,
                 {{entry, out, {"again", 3, market ? 0. : 2., 0, 1}}, {{"stop", End::Empty}}, 1},
                 [market](Program& p, int bar) {
                     if (bar == 1) p.trade(1, "entry");
                     if (bar != 2) return;
                     p.send(flat(), "out");
                     p.send(flat(), "stop", no::Stop{p.at(-5)});
                     p.trade(1, "again", market ? no::Trigger{no::Market{}} : no::Trigger{no::Stop{p.at(2)}});
                 });
        });
    // A trail does what every other close does. Sent before the entry it has its
    // turn first and finds nothing. In a run that trades right after the
    // calculation the entry is there before the trail has a turn.
    // expectation corrected: "trail before the opening" closes at 5 in both runs ->
    // it ends without effect where the next opening trades, as in version 1.16.0.
    for (const auto closing : {NativeCloseExecution::NextEligiblePoint, NativeCloseExecution::AfterCalculation}) {
        const bool after = closing == NativeCloseExecution::AfterCalculation;
        Outcome expected{{{"entry", 0, 0, 0, 1}, {"trail", 3, 5, 1, 0}}, {}, 0};
        if (!after) expected = {{{"entry", 0, 0, 0, 1}}, {{"trail", End::Empty}}, 1};
        test((label + (after ? "trail before the opening, after the calculation"
                             : "trail before the opening")).c_str(), [&] {
            play(side, {{0, 0}, {0, 6}, {6, 0}}, expected, [](Program& p, int bar) {
                     if (bar != 1) return;
                     p.send(flat(), "trail", no::Trail{1, p.at(3)});
                     p.trade(1, "entry");
                 }, {}, {}, {}, closing);
        });
    }
}

// What a close finds at the one turn it has. The orders sent before it that this
// price reaches go first, and the close takes what they leave or open. If that is
// nothing it ends, and an order behind it or at a price further away opens a lot
// that it does not touch. Version 1.16.0 trades every one of these rows alike.
void check_one_turn(double side, const std::string& label) {
    const Trade out{"out", 3, 0, 1, 0};
    const auto row = [&](const std::string& name, const Bars& path, const Outcome& expected,
                         const Program::Step& calls,
                         NativeCloseExecution closing = NativeCloseExecution::NextEligiblePoint,
                         const std::function<void(Program&, const std::string&)>& notice = {},
                         const Program::Step& hook = {}) {
        test((label + name).c_str(), [&] { play(side, path, expected, calls, hook, {}, notice, closing); });
    };
    // The first calculation buys one unit.
    const auto held = [](const Program::Step& calls) -> Program::Step {
        return [calls](Program& p, int bar) {
            if (bar == 1) p.trade(1, "entry");
            calls(p, bar);
        };
    };
    const auto pair = [](Program& p, bool stop_first, bool grouped = false) {
        const auto group = [&](std::int64_t cohort) { return grouped ? member(cohort) : no::Group{no::NoGroup{}}; };
        if (stop_first) p.send(flat(), "stop", no::Stop{p.at(-1)}, group(1));
        p.send(flat(), "limit", no::Limit{p.at(2)}, group(2));
        if (!stop_first) p.send(flat(), "stop", no::Stop{p.at(-1)}, group(1));
    };

    // The open reaches the close that was sent first. The second one has its turn
    // behind it and finds nothing, so it is over when a purchase below trades. A
    // limit sent first has met the position at its turn and ends with it.
    // expectation corrected: the second close ends with the position -> without
    // effect, because "behind the orders sent before it" (the page) counts a close too.
    for (const bool stop : {true, false})
        row(std::string("the open reaches the ") + (stop ? "stop" : "limit") + " of two closes",
            stop ? Bars{{0, 0}, {0, 0}, {-3, -3}} : Bars{{0, 0}, {0, 0}, {3, 3}},
            {{entry, {stop ? "stop" : "limit", 3, stop ? -3. : 3., 1, 0}}, {{stop ? "limit" : "stop", End::Empty}}, 0},
            held([&pair, stop](Program& p, int bar) { if (bar == 2) pair(p, stop); }));
    for (const bool stop : {true, false})
        row(std::string("a purchase below two closes, the ") + (stop ? "stop" : "limit") + " sent first",
            {{0, 0}, {0, 0}, {-3, -5}, {-5, 3}},
            {{entry, {"stop", 3, -3, 1, 0}, {"lower", 3, -4, 0, 1}}, {{"limit", stop ? End::Empty : End::Gone}}, 1},
            held([&pair, stop](Program& p, int bar) {
                if (bar == 1) p.trade(1, "lower", no::Limit{p.at(-4)});
                if (bar == 2) pair(p, stop);
            }));
    row("a purchase below an old stop and a new one", {{0, 0}, {0, 0}, {0, 0}, {-3, -5}},
        {{entry, {"old", 4, -3, 1, 0}, {"lower", 4, -4, 0, 1}}, {{"new", End::Empty}}, 1},
        held([](Program& p, int bar) {
            if (bar == 1) p.trade(1, "lower", no::Limit{p.at(-4)});
            if (bar == 2) p.send(flat(), "old", no::Stop{p.at(-1)});
            if (bar == 3) p.send(flat(), "new", no::Stop{p.at(-0.5)});
        }));
    // A trail is such a close too. The open jumps over its stop.
    row("a new stop behind an old trail", {{0, 0}, {0, 0}, {0, 0}, {-3, -3}},
        {{entry, {"trail", 4, -3, 1, 0}}, {{"new", End::Empty}}, 0}, held([](Program& p, int bar) {
            if (bar == 2) p.send(flat(), "trail", no::Trail{1});
            if (bar == 3) p.send(flat(), "new", no::Stop{p.at(-8)});
        }));

    // The purchase was sent before the stop, but the open does not reach it. The
    // stop has its turn at the open. A replace is a new call with one turn too.
    row("a purchase below the stop behind a close", {{0, 0}, {0, 0}, {0, -4}},
        {{entry, out, {"lower", 3, -3, 0, 1}}, {{"stop", End::Empty}}, 1}, held([](Program& p, int bar) {
            if (bar == 1) p.trade(1, "lower", no::Limit{p.at(-3)});
            if (bar != 2) return;
            p.send(flat(), "out");
            p.send(flat(), "stop", no::Stop{p.at(-2)});
        }));
    no::RequestHandle moved;
    const auto move_stop = [&moved](Program& p) {
        auto next = flat("stop");
        next.trigger = no::Stop{p.at(-5)};
        REQUIRE(p.replace(moved, next).status == no::ReplaceStatus::Replaced);
    };
    row("a purchase above the stop moved behind a close", {{0, 0}, {0, 0}, {0, 0}, {0, -6}},
        {{entry, {"out", 4, 0, 1, 0}, {"lower", 4, -3, 0, 1}}, {{"stop", End::Empty}}, 1},
        held([&](Program& p, int bar) {
            if (bar == 1) p.trade(1, "lower", no::Limit{p.at(-3)});
            if (bar == 2) moved = p.send(flat(), "stop", no::Stop{p.at(-4)});
            if (bar != 3) return;
            p.send(flat(), "out");
            move_stop(p);
        }));

    // A trail does the same. It would ride on the new lot from the open.
    row("a trail between a close and an opening", {{0, 0}, {0, 0}, {0, 2}, {2, 0.5}},
        {{entry, out, {"again", 3, 0, 0, 1}}, {{"trail", End::Empty}}, 1}, held([](Program& p, int bar) {
            if (bar != 2) return;
            p.send(flat(), "out");
            p.send(flat(), "trail", no::Trail{1});
            p.trade(1, "again");
        }));
    // The members of a cancel group end one by one. None of them has traded.
    for (const int bar_again : {3, 4})
        row(std::string("two closes in a group, an opening ") + (bar_again == 3 ? "behind them" : "a bar later"),
            bar_again == 3 ? Bars{{0, 0}, {0, 0}, {0, -2}, {-2, 3}} : Bars{{0, 0}, {0, 0}, {0, 0}, {0, -2}, {-2, 3}},
            {{entry, out, {"again", bar_again, 0, 0, 1}}, {{"stop", End::Empty}, {"limit", End::Empty}}, 1},
            held([&pair, bar_again](Program& p, int bar) {
                if (bar == 2) {
                    p.send(flat(), "out");
                    pair(p, true, true);
                }
                if (bar == bar_again - 1) p.trade(1, "again");
            }));

    // One of two units is left for the stop.
    row("a close of one unit before the stop", {{0, 0}, {0, 0}, {0, -2}},
        {{entry, {"more", 2, 0, 0, 1}, out, {"stop", 3, -1, 1, 0}}, {}, 0}, held([](Program& p, int bar) {
            if (bar == 1) p.trade(1, "more");
            if (bar != 2) return;
            p.send(reduce(1), "out");
            p.send(flat(), "stop", no::Stop{p.at(-1)});
        }));
    // A turn in two orders. Between them the stop finds nothing. Behind them it
    // finds the new position, whose stop is reached at once.
    for (const bool between : {true, false}) {
        Outcome expected{{entry, out, {"turn", 3, 0, 0, -1}}, {}, -1};
        if (between) expected.rest["stop"] = End::Empty;
        else {
            expected.trades.push_back({"stop", 3, 0, 1, 0});
            expected.left = 0;
        }
        row(std::string("a turn in two orders, the stop ") + (between ? "between" : "behind") + " them",
            {{0, 0}, {0, 0}, {0, 0}}, expected, held([between](Program& p, int bar) {
                if (bar != 2) return;
                p.send(flat(), "out");
                if (!between) p.trade(-1, "turn");
                p.send(flat(), "stop", no::Stop{p.at(-1)});
                if (between) p.trade(-1, "turn");
            }));
    }

    // Nothing is held at the call. A stop sent at every close ends at every next
    // open, and none is left when the purchase below them trades.
    row("two stops while a purchase waits", {{0, 0}, {0, 0}, {0, -4}},
        {{{"lower", 3, -3, 0, 1}}, {{"stop 1", End::Empty}, {"stop 2", End::Empty}}, 1}, [](Program& p, int bar) {
            if (bar == 1) p.trade(1, "lower", no::Limit{p.at(-3)});
            if (bar < 3) p.send(flat(), bar == 1 ? "stop 1" : "stop 2", no::Stop{p.at(-2)});
        });
    // Alone in the book it has that turn as well. What is bought at once a bar later
    // is not its own.
    row("a stop alone, bought at once a bar later", {{0, 0}, {0, 0}, {0, -6}},
        {{{"later", 2, 0, 0, 1}}, {{"stop", End::Empty}}, 1}, [](Program& p, int bar) {
            if (bar == 1) p.send(flat(), "stop", no::Stop{p.at(-4)});
            if (bar == 2) apply(p, p.trade(1, "later"));
        });
    // It ends also where the purchase stands in its cancel group, and leaves it be.
    row("a stop in the group of a purchase that waits", {{0, 0}, {0, 3}, {3, -6}},
        {{{"entry", 2, 2, 0, 1}}, {{"stop", End::Empty}}, 1}, [](Program& p, int bar) {
            if (bar != 1) return;
            p.send(tx(p.side), "entry", no::Stop{p.at(2)}, member(1));
            p.send(flat(), "stop", no::Stop{p.at(-5)}, member(2));
        });
    // The order of the calls decides at a price that both can trade at. The stop
    // behind the purchase has a lot, the one before it has none.
    for (const bool behind : {true, false}) {
        Outcome expected{{{"entry", 2, 0, 0, 1}, {"stop", 2, -5, 1, 0}}, {}, 0};
        if (!behind) expected = {{{"entry", 2, 0, 0, 1}}, {{"stop", End::Empty}}, 1};
        row(std::string("a stop ") + (behind ? "behind" : "before") + " the purchase", {{0, 0}, {0, -6}}, expected,
            [behind](Program& p, int bar) {
                if (bar != 1) return;
                if (behind) p.trade(1, "entry");
                p.send(flat(), "stop", no::Stop{p.at(-5)});
                if (!behind) p.trade(1, "entry");
            });
    }
    // Where the market orders trade first, the stop before the purchase has its lot:
    // in a run that trades right after the calculation, and from the hook at the open.
    row("right after the calculation, a stop before the purchase", {{0, 0}, {0, -6}},
        {{{"entry", 0, 0, 0, 1}, {"stop", 2, -5, 1, 0}}, {}, 0}, [](Program& p, int bar) {
            if (bar != 1) return;
            p.send(flat(), "stop", no::Stop{p.at(-5)});
            p.trade(1, "entry");
        }, NativeCloseExecution::AfterCalculation);
    row("from the hook at the open, a stop before the purchase", {{0, 0}, {0, -6}},
        {{{"entry", 2, 0, 0, 1}, {"stop", 2, -5, 1, 0}}, {}, 0}, [](Program&, int) {},
        NativeCloseExecution::NextEligiblePoint, {}, [](Program& p, int bar) {
            if (bar != 2) return;
            p.send(flat(), "stop", no::Stop{p.at(-5)});
            p.trade(1, "entry");
        });
    row("right after the calculation, closed and opened around the stop", {{0, 0}, {0, 0}, {0, -2}},
        {{{"entry", 0, 0, 0, 1}, {"out", 0, 0, 1, 0}, {"again", 0, 0, 0, 1}, {"stop", 3, -1, 1, 0}}, {}, 0},
        held([](Program& p, int bar) {
            if (bar != 2) return;
            p.send(flat(), "out");
            p.send(flat(), "stop", no::Stop{p.at(-1)});
            p.trade(1, "again");
        }), NativeCloseExecution::AfterCalculation);

    // A trade at once is no turn of the orders that wait. The stop sees what is
    // held at the next open.
    row("sold at once, an opening behind the stop", {{0, 0}, {0, 0}, {0, -2}},
        {{entry, {"out", 0, 0, 1, 0}, {"again", 3, 0, 0, 1}}, {{"stop", End::Empty}}, 1},
        held([](Program& p, int bar) {
            if (bar != 2) return;
            p.send(flat(), "stop", no::Stop{p.at(-1)});
            p.trade(1, "again");
            apply(p, p.trade(-1, "out"));
        }));
    row("bought, sold and bought at once behind the stop", {{0, 0}, {0, -6}},
        {{{"entry", 1, 0, 0, 1}, {"out", 1, 0, 1, 0}, {"again", 1, 0, 0, 1}, {"stop", 2, -5, 1, 0}}, {}, 0},
        [](Program& p, int bar) {
            if (bar != 1) return;
            p.send(flat(), "stop", no::Stop{p.at(-5)});
            apply(p, p.trade(1, "entry"));
            apply(p, p.trade(-1, "out"));
            apply(p, p.trade(1, "again"));
        });
    // The program hears of a fill before the next turn. The stop still stands in
    // that notice: it can be moved, and it takes what the notice has bought.
    row("the notice of the close moves the stop", {{0, 0}, {0, 0}, {0, 0}},
        {{entry, out}, {{"stop", End::Empty}}, 0}, held([&moved](Program& p, int bar) {
            if (bar != 2) return;
            p.send(flat(), "out");
            moved = p.send(flat(), "stop", no::Stop{p.at(-4)});
        }), NativeCloseExecution::NextEligiblePoint, [&move_stop](Program& p, const std::string& traded) {
            if (traded == "out") move_stop(p);
        });
    for (const bool priced : {false, true})
        row(std::string("the notice of the close ") + (priced ? "at a stop " : "") + "buys at once",
            {{0, 0}, {0, 0}, {0, -6}},
            {{entry, out, {"again", 3, 0, 0, 1}, {"stop", 3, -5, 1, 0}}, {}, 0}, held([priced](Program& p, int bar) {
                if (bar != 2) return;
                p.send(flat(), "out", priced ? no::Trigger{no::Stop{p.at(1)}} : no::Trigger{no::Market{}});
                p.send(flat(), "stop", no::Stop{p.at(-5)});
            }), NativeCloseExecution::NextEligiblePoint, [](Program& p, const std::string& traded) {
                if (traded == "out") apply(p, p.trade(1, "again"));
            });
}

// A stop from an earlier calculation had its position before the turn came.
// A replace is a new call, whatever it keeps of the old one.
void check_earlier(double side, const std::string& label) {
    test((label + "stop of an earlier calculation").c_str(), [&] {
        play(side, {{0, 0}, {0, 0}, {0, 0}, {0, 6}, {6, -6}},
             {{entry, {"turn", 4, 0, 1, -1}, {"new", 4, 4, 1, 0}}, {{"old", End::Gone}}, 0},
             [](Program& p, int bar) {
                 if (bar == 1) p.trade(1, "entry");
                 if (bar == 2) p.send(flat(), "old", no::Stop{p.at(-5)});
                 if (bar != 3) return;
                 p.turn();
                 p.send(flat(), "new", no::Stop{p.at(4)});
             });
    });
    // The old stop takes all before the new limit has its turn. An opening further
    // away doesn't keep the limit for the lot it may bring.
    // expectation corrected: the limit ends with the position -> without effect,
    // because nothing is held at its turn. The page says so above.
    test((label + "stop of an earlier calculation beside a new limit").c_str(), [&] {
        play(side, {{0, 0}, {0, 0}, {0, 0}, {-10, -10}},
             {{entry, {"old", 4, -10, 1, 0}}, {{"new", End::Empty}, {"more", End::Works}}, 0},
             [](Program& p, int bar) {
                 if (bar == 1) p.trade(1, "entry");
                 if (bar == 2) p.send(flat(), "old", no::Stop{p.at(-5)});
                 if (bar != 3) return;
                 p.trade(1, "more", no::Limit{p.at(-15)});
                 p.send(flat(), "new", no::Limit{p.at(10)});
             });
    });
    for (const bool behind : {true, false})
        for (const bool handle : {false, true})
            for (const bool binding : {false, true}) {
                const std::string name = label + "moved " + (behind ? "behind" : "before") + " the turn"
                    + (handle ? ", keeps its handle" : "") + (binding ? ", keeps its binding" : "");
                test(name.c_str(), [&] {
                    // expectation corrected: moved before the turn, the stop ends with
                    // the old position -> it trades, because that position has reached
                    // 4 and the call that moved the stop came first.
                    Outcome expected{{entry, {"turn", 4, 0, 1, -1}, {"stop", 4, 4, 1, 0}}, {}, 0};
                    if (!behind) expected = {{entry, {"stop", 4, 0, 1, 0}}, {{"turn", End::Refused}}, 0};
                    no::RequestHandle stop;
                    play(side, later, expected, [&](Program& p, int bar) {
                        if (bar == 1) p.trade(1, "entry");
                        if (bar == 2) stop = p.send(flat(), "stop", no::Stop{p.at(-5)});
                        if (bar != 3) return;
                        if (behind) p.turn();
                        auto next = flat("stop");
                        next.trigger = no::Stop{p.at(4)};
                        no::ReplaceOptions keep;
                        keep.keep_handle = handle;
                        keep.keep_binding = binding;
                        REQUIRE(p.replace(stop, next, keep).status == no::ReplaceStatus::Replaced);
                        if (!behind) p.turn();
                    });
                });
            }
}

// Something else ends the old position before the order that turns has its
// turn. The stop sent behind that order has met nothing yet, so it doesn't end
// with the old position. It closes what the order opens.
void check_ended_first(double side, const std::string& label) {
    // The open reaches two stops, and the older one trades first.
    test((label + "an older close trades first").c_str(), [&] {
        play(side, {{0, 0}, {0, 0}, {0, 0}, {-5, 6}},
             {{entry, {"old", 4, -5, 1, 0}, {"turn", 4, -5, 0, -2}, {"stop", 4, 3, 2, 0}}, {}, 0},
             [](Program& p, int bar) {
                 if (bar == 1) p.trade(1, "entry");
                 if (bar == 2) p.send(flat(), "old", no::Stop{p.at(-4)});
                 if (bar != 3) return;
                 p.trade(-2, "turn", no::Stop{p.at(-3)});
                 p.send(flat(), "stop", no::Stop{p.at(3)});
             });
    });
    // The program sells its unit at once while the order that turns waits for
    // the next open. A target on the other side then has nothing to reverse.
    for (const bool reverse : {false, true})
        test((label + (reverse ? "sold at once, ReverseTo refused" : "sold at once, Transact opens")).c_str(), [&] {
            Outcome expected{{entry, {"out", 0, 0, 1, 0}}, {{"old", End::Gone}}, 0};
            if (reverse) {
                expected.rest["turn"] = End::Refused;
                expected.rest["stop"] = End::Empty;
            } else {
                expected.trades.push_back({"turn", 4, 0, 0, -2});
                expected.trades.push_back({"stop", 4, 4, 2, 0});
            }
            play(side, later, expected, [reverse](Program& p, int bar) {
                if (bar == 1) p.trade(1, "entry");
                if (bar == 2) p.send(flat(), "old", no::Stop{p.at(-5)});
                if (bar != 3) return;
                if (reverse) p.turn();
                else p.trade(-2, "turn");
                p.send(flat(), "stop", no::Stop{p.at(4)});
                apply(p, p.trade(-1, "out"));
            });
        });
}

// Getting a position is no event of a group. Its members work on each other
// as ever, and a priced turn in the group ends the others when it trades.
void check_groups(double side, const std::string& label) {
    test((label + "reduce group behind the turn").c_str(), [&] {
        play(side, back,
             {{{"entry", 2, 0, 0, 2}, {"turn", 3, 0, 2, -2}, {"limit", 3, -4, 1, 0}, {"stop", 4, 4, 1, 0}}, {}, 0},
             [](Program& p, int bar) {
                 if (bar == 1) p.trade(2, "entry");
                 if (bar != 2) return;
                 p.turn(2);
                 p.send(reduce(2), "stop", no::Stop{p.at(4)}, member(1, no::GroupEffect::Reduce));
                 p.send(reduce(1), "limit", no::Limit{p.at(-4)}, member(2, no::GroupEffect::Reduce));
             });
    });
    // A ReverseTo takes no group, so the order that turns sells two units here.
    test((label + "turn in the close's cancel group").c_str(), [&] {
        play(side, {{0, 0}, {0, 0}, {-2, 6}, {6, 6}},
             {{entry, {"turn", 3, -2, 1, -1}}, {{"stop", End::Group}}, -1}, [](Program& p, int bar) {
                 if (bar == 1) p.trade(1, "entry");
                 if (bar != 2) return;
                 p.send(tx(-2 * p.side), "turn", no::Stop{p.at(-1)}, member(1));
                 p.send(flat(), "stop", no::Stop{p.at(4)}, member(2));
             });
    });
}

// The rule is the same wherever the program sends the pair from.
void check_senders(double side, const std::string& label) {
    const Program::Step first = [](Program& p, int bar) { if (bar == 1) p.trade(1, "entry"); };
    const auto pair = [](Program& p) {
        p.turn();
        p.send(flat(), "stop", no::Stop{p.at(4)});
    };
    test((label + "both from the hook at the open").c_str(), [&] {
        play(side, later, {{entry, turned, {"stop", 4, 4, 1, 0}}, {}, 0}, first,
             [&](Program& p, int bar) { if (bar == 3) pair(p); });
    });
    // The entry trades at the close of the first bar, where a market order
    // and a price sent from its notice wait for the same next round.
    test((label + "both from the notice of a fill").c_str(), [&] {
        play(side, {{0, 0}, {0, 6}, {6, 6}},
             {{{"entry", 0, 0, 0, 1}, {"turn", 0, 0, 1, -1}, {"stop", 2, 4, 1, 0}}, {}, 0}, first, {}, {},
             [&](Program& p, const std::string& traded) { if (traded == "entry") pair(p); },
             NativeCloseExecution::AfterCalculation);
    });
    // The entry trades at an open. What its notice sends at a price "has its first
    // turn where the next stretch begins, at the same price", and a market order
    // waits for the next opening (the same page). So the stop meets the lot, and
    // the turn ends both at the next open.
    for (const bool behind : {true, false})
        test((label + "from the notice of a fill at the open, stop "
              + (behind ? "behind" : "before") + " the turn").c_str(), [&] {
            play(side, later, {{entry, turned}, {{"stop", End::Gone}}, -1}, first, {}, {},
                 [behind](Program& p, const std::string& traded) {
                     if (traded != "entry") return;
                     if (behind) p.turn();
                     p.send(flat(), "stop", no::Stop{p.at(-5)});
                     if (!behind) p.turn();
                 });
        });
    test((label + "stop from the notice of the turn").c_str(), [&] {
        play(side, against, {{entry, turned, {"stop", 3, 4, 1, 0}}, {}, 0}, [](Program& p, int bar) {
            if (bar == 1) p.trade(1, "entry");
            if (bar == 2) p.turn();
        }, {}, {}, [](Program& p, const std::string& traded) {
            if (traded == "turn") p.send(flat(), "stop", no::Stop{p.at(4)});
        });
    });
    // The page's other way: the stop names the order that turns as its owner.
    test((label + "stop waits for the turn").c_str(), [&] {
        play(side, against, {{entry, turned, {"stop", 3, 4, 1, 0}}, {}, 0}, [](Program& p, int bar) {
            if (bar == 1) p.trade(1, "entry");
            if (bar != 2) return;
            auto close = flat("stop");
            close.owner = no::WaitForApplied{p.turn()};
            close.trigger = no::Stop{p.at(4)};
            put(p, close);
        });
    });
}

} // namespace

int main() {
    for (const double side : {1., -1.}) {
        const std::string label = side > 0 ? "long, " : "short, ";
        check_pairs(side);
        check_kinds(side, label);
        check_named(side, label);
        check_priced_turn(side, label);
        check_after_calculation(side, label);
        check_refused(side, label);
        check_flat(side, label);
        check_one_turn(side, label);
        check_earlier(side, label);
        check_ended_first(side, label);
        check_groups(side, label);
        check_senders(side, label);
    }
    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures != 0;
}
