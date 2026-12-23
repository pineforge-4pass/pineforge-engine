// SPDX-License-Identifier: Apache-2.0
// "The chart's own close can differ from the last sub-bar's close or from the
// last sample. It is then no price for a program's orders, whether at market or
// at a price: what stands or is sent there has its next look at the next
// opening, or, at market, in the round after the closing calculation in a run
// that trades there. The account still looks at the chart's close"
// "The bar begins at the first sub-bar's open, also if the chart gives another
// one. The hook at the open, the orders, the margin call, the limits and the day
// they count from, the bar so far and the first calculation of a run that
// calculates at every modeled point all start there."
// (docs/pages/native-engine.md, "Sub-bars"). Every row runs from a long and as
// its mirror image, with a chart price that is the smaller bars' own and with
// others: the trades stay the same. A script's order does trade at the chart's
// prices; separate_open and separate_close in test_order_link_small_bars.cpp
// hold that.
#include "native_current_fixture.hpp"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

// Bars count from one. Prices are offsets from 100 and units count on the side
// of the first position, so a turn opens -1.
struct Trade { std::string label; int bar; double offset, closed, opened; };
using Path = std::array<double, 4>; // open, both extremes, close

// How the smaller bars reach the orders: along the way between their corners,
// at every corner as a price of its own, or at samples alone.
enum class Way { Walked, Corners, Samples };

struct Program : Host {
    using Step = std::function<void(Program&)>;
    explicit Program(double way, bool enters = true) : side(way) {
        calculation = [this, enters](Host&) {
            if (calculations == 1 && enters) trade(1, "entry");
            if (calculations == 2) {
                held = physical_position().signed_units * side;
                if (at_close) at_close(*this);
            }
        };
    }
    double side, held = 0;
    Step after_last;  // runs once, behind the last smaller bar of chart bar 2
    Step after_first; // and this one behind its first, which stands still at 0
    Step at_close;    // in the closing calculation of bar 2
    // In the hook at the open of a bar, with the bar's number.
    std::function<void(Program&, int)> at_open;
    Step at_first_price; // in the calculation at the first price of bar 3

    void on_native_sub_bar(const Bar&, const NativeDecisionContext& at) override {
        const Step& step = at.is_terminal_sub_bar ? after_last : after_first;
        if (calculations == 1 && step) step(*this);
    }
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        if (at_open) at_open(*this, calculations + 1);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent*) override {
        if (reason == NativeCalculationReason::BarClose) on_native_bar(bar, context);
        else if (calculations == 2 && at_first_price) std::exchange(at_first_price, {})(*this);
    }
    double at(double offset) const { return 100 + side * offset; }
    double quote() const { return current_execution_point().value().price; }
    void send(no::Request request, const char* label, no::Trigger trigger = no::Market{}) {
        request.label = label;
        request.trigger = trigger;
        put(*this, request);
    }
    void trade(double units, const char* label, no::Trigger trigger = no::Market{}) {
        send(tx(side * units), label, trigger);
    }
    void turn(bool reverse = true) {
        if (reverse) send({no::ReverseTo{-side}, "", ""}, "turn");
        else trade(-2, "turn");
    }
    // Answers the fill with this label once it is heard.
    void on_fill(const char* label, Step answer) {
        notification = [this, label, answer](Host&, const no::ExecutionAppliedEvent& fill) {
            if (fill.request().label == label) answer(*this);
        };
    }
};

struct Course {
    double close;    // the chart's own close of bar 2, whose smaller bars end at 2
    Path next;       // the smaller bars of bar 3
    Way way = Way::Walked;
    NativeCloseExecution closing = NativeCloseExecution::NextEligiblePoint;
    std::optional<double> loss; // the account's limit
    double open = 0;                 // the chart's own open of bar 2, whose smaller bars open at 0
    std::optional<double> next_open; // the chart's own open of bar 3
    bool next_day = false;           // bar 3 begins a day
    std::function<void(NativeRunSpec&)> account; // what the account is held to
};

// Bar 1 stands still. Bar 2 opens at 0 and its smaller bars go to 4 and back
// to 2. The entry trades at the first opening after calculation 1.
std::vector<no::ExecutionAppliedEvent> play(Program& program, const Course& course,
                                            const std::vector<Trade>& trades, double left,
                                            std::size_t working = 0) {
    auto setup = spec("last-smaller-bar");
    setup.input_tf = setup.script_tf = "2";
    setup.close_execution = course.closing;
    setup.exact_waypoint_execution = course.way == Way::Corners;
    if (program.at_first_price) setup.calculation = NativeCalculationTrigger::EveryModeledPoint;
    if (course.loss) {
        setup.risk.emplace().max_intraday_loss = NativeLossLimit{*course.loss, false};
        setup.risk->action = NativeRiskAction::FlattenAndBlock;
    }
    if (course.account) course.account(setup);
    const auto bar = [&](int minute, const Path& path) {
        const double one = program.at(path[1]), other = program.at(path[2]);
        return Bar{program.at(path[0]), std::max(one, other), std::min(one, other), program.at(path[3]),
                   1, T + int64_t(minute) * 60000};
    };
    const Path still{0, 0, 0, 0};
    const Path& next = course.next;
    const double end = next[3];
    const int third = course.next_day ? 24 * 60 : 4;
    IntrabarPath::lower_tf smaller;
    smaller.tf = "1";
    if (course.way == Way::Samples)
        smaller.sample_eligibility = IntrabarPath::SampleEligibility::DistributionSamples;
    smaller.bars = {bar(0, still), bar(1, still), bar(2, still), bar(3, {0, 4, 0, 2}),
                    bar(third, next), bar(third + 1, {end, end, end, end})};
    setup.intrabar.value = smaller;
    REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
    const double open = course.open, close = course.close, next_open = course.next_open.value_or(next[0]);
    const Bar chart[]{bar(0, still),
                      bar(2, {open, std::max({4., open, close}), std::min({0., open, close}), close}),
                      bar(third, {next_open, std::max({next[1], next[2], next_open}),
                                  std::min({next[1], next[2], next_open}), end})};
    program.run(chart, 3);
    completed(program);

    auto fills = events<no::ExecutionAppliedEvent>(program);
    if (fills.size() != trades.size())
        for (const auto& fill : fills)
            std::printf(" chart open %g, close %g, next open %g: bar %d %s %g\n", program.at(open),
                        program.at(close), program.at(next_open), fill.interval_index() + 1,
                        fill.request().label.c_str(), fill.resolved_price);
    REQUIRE(fills.size() == trades.size());
    for (std::size_t i = 0; i < fills.size(); ++i) {
        CHECK(fills[i].request().label == trades[i].label);
        CHECK(fills[i].interval_index() == trades[i].bar - 1);
        near(fills[i].resolved_price, program.at(trades[i].offset));
        near(fills[i].closed_units, trades[i].closed);
        near(fills[i].opened_units, program.side * trades[i].opened);
    }
    near(program.physical_position().signed_units, program.side * left);
    CHECK(program.native_working_requests().size() == working);
    return fills;
}

const Trade entry{"entry", 2, 0, 0, 1};

template<class Row> void each_way(Row row) {
    for (const double side : {1., -1.})
        for (const Way way : {Way::Walked, Way::Corners, Way::Samples}) row(side, way);
}

// Sent behind the last smaller bar, the turn trades at the opening. The stop
// behind it covers the new position from there on.
void turn_and_the_stop_behind_it() {
    each_way([](double side, Way way) {
        for (const double close : {2., 3., -3.}) for (const bool reverse : {true, false}) {
            Program program(side);
            program.after_last = [reverse](Program& p) {
                p.turn(reverse);
                p.send(flat(), "stop", no::Stop{p.at(4)});
            };
            play(program, {close, {1, 4, 1, 4}, way},
                 {entry, {"turn", 3, 1, 1, -1}, {"stop", 3, 4, 1, 0}}, 0);
        }
    });
}

// Only the chart's close reaches the price. The order trades at the next
// opening if that reaches it too, and works on if not.
void price_that_the_chart_close_alone_reaches() {
    each_way([](double side, Way way) {
        for (const bool stop : {true, false}) for (const bool standing : {true, false})
            for (const bool reached : {true, false}) {
                const double beyond = stop ? -3 : 6, open = !reached ? 1 : stop ? -4 : 7;
                const auto close_all = [stop](Program& p) {
                    p.send(flat(), "close", stop ? no::Trigger{no::Stop{p.at(-2)}}
                                                 : no::Trigger{no::Limit{p.at(5)}});
                };
                for (const double close : {2., beyond}) {
                    Program program(side);
                    if (standing) program.on_fill("entry", close_all);
                    else program.after_last = close_all;
                    std::vector<Trade> trades{entry};
                    if (reached) trades.push_back({"close", 3, open, 1, 0});
                    play(program, {close, {open, open, open, open}, way}, trades, !reached, !reached);
                }
            }
    });
}

// The best price of a trailing stop is 4, never the chart's own close or open.
// Nor does the chart's own open reach the stop.
void trailing_stop_does_not_follow_the_chart() {
    each_way([](double side, Way way) {
        for (const double close : {2., 6.}) for (const double open : {2.5, 6., 0.}) {
            Program program(side);
            program.on_fill("entry", [](Program& p) { p.send(reduce(1), "trail", no::Trail{3}); });
            Course course{close, {2.5, 2.5, 1, 1}, way};
            course.next_open = open;
            play(program, course, {entry, {"trail", 3, 1, 1, 0}}, 0);
        }
    });
}

// A run that trades after its calculation has a round at the chart's close, for market
// orders alone. One more unit is bought in it. The trail looks at no price there, as in
// version 1.16.0: its best is 4 in the notice of that fill too, and it sells at 4 - 3 = 1.
void round_after_the_calculation_moves_no_trail() {
    each_way([](double side, Way way) {
        for (const double close : {2., 6.}) {
            Program program(side);
            no::RequestHandle trail;
            program.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
                auto request = reduce(1, "trail");
                request.trigger = no::Trail{3};
                if (fill.request().label == "entry") trail = put(h, request);
                if (fill.request().label == "add") near(h.trail_state(trail).value().best_price, program.at(4));
            };
            program.at_close = [](Program& p) { p.trade(1, "add"); };
            play(program, {close, {2.5, 2.5, 1, 1}, way, NativeCloseExecution::AfterCalculation},
                 {{"entry", 1, 0, 0, 1}, {"add", 2, close, 0, 1}, {"trail", 3, 1, 1, 0}}, 1);
        }
    });
}

// Calculation 1 buys the one lot of a roster and sends a trail that sells all that the
// roster holds.
struct Roster : Program {
    explicit Roster(double way) : Program(way, false) {
        calculation = [this](Host&) {
            if (calculations == 1) begin();
            if (calculations == 2) at_close(*this);
        };
    }
    no::CohortHandle members;
    no::RequestHandle first, trail;

    void begin() {
        members = cohort_open();
        first = put(*this, tx(side, "entry"));
        cohort_add(members, first);
        no::Request close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, "trail", ""};
        close.owner = no::BindCohort{members};
        close.trigger = no::Trail{3};
        trail = put(*this, close);
    }
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
};

// The program takes the lot off the roster in the closing calculation. The trail has seen
// the last smaller close, wherever the chart closes, as in version 1.16.0, so its best
// price stays 4. The next lot is bought at 2.5, above the stop, and sold at 4 - 3 = 1.
void roster_left_in_the_closing_calculation() {
    each_way([](double side, Way way) {
        for (const double close : {2., 6.}) {
            Roster program(side);
            program.at_close = [&](Program& p) {
                p.cohort_remove(program.members, program.first);
                p.cohort_add(program.members, put(p, tx(side, "second")));
            };
            play(program, {close, {2.5, 2.5, 1, 1}, way},
                 {entry, {"second", 3, 2.5, 0, 1}, {"trail", 3, 1, 1, 0}}, 1);
        }
    });
}

// "While nothing of the roster is held, no price counts for its trail, neither for its
// start nor for its best price" (docs/pages/native-engine.md). The lot is taken off at 0,
// where the trail has started. The way goes to 4 and ends at 2, and behind it the next lot
// is bought at once. The best price stays 0, and the stop is at 0 - 3 = -3.
void roster_empty_on_the_last_way() {
    each_way([](double side, Way way) {
        Roster program(side);
        program.after_first = [&](Program& p) { p.cohort_remove(program.members, program.first); };
        program.after_last = [&](Program& p) {
            const auto next = put(p, tx(side, "next"));
            p.cohort_add(program.members, next);
            apply(p, next);
        };
        program.at_close = [&](Program& p) {
            const auto state = p.trail_state(program.trail);
            REQUIRE(state && state->activated);
            near(state->best_price, p.at(0));
            near(state->current_level, p.at(-3));
        };
        play(program, {2, {-1, -1, -3, -3}, way},
             {entry, {"next", 2, 2, 0, 1}, {"trail", 3, -3, 1, 0}}, 1);
    });
}

// "A running trail has seen the price at which the program stands"
// (docs/pages/native-engine.md), so it has seen the last smaller close, wherever the
// chart closes, as in version 1.16.0. The position turns at 4. Its trail starts there
// and goes with the last way down to 2: its stop stands at 5, also in a replacement
// that keeps the trail's state in the closing calculation.
void last_smaller_close_moves_a_trail() {
    each_way([](double side, Way way) {
        for (const double close : {2., 1., 3.}) for (const bool again : {false, true}) {
            Program program(side);
            no::RequestHandle trail;
            auto request = reduce(1, "trail");
            request.trigger = no::Trail{3};
            program.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
                const auto& label = fill.request().label;
                if (label == "entry") program.trade(-2, "turn", no::Limit{program.at(4)});
                if (label == "turn") trail = put(h, request);
            };
            program.at_close = [&](Program& p) {
                const auto state = p.trail_state(trail);
                REQUIRE(state && state->activated);
                near(state->best_price, p.at(2));
                near(state->current_level, p.at(5));
                if (!again) return;
                no::ReplaceOptions options;
                options.retain_trigger_state = true;
                REQUIRE(p.replace(trail, request, options).status == no::ReplaceStatus::Replaced);
            };
            play(program, {close, {5, 5, 5, 5}, way},
                 {entry, {"turn", 2, 4, 1, -1}, {"trail", 3, 5, 1, 0}}, 0);
            const auto starts = events<no::ActivatedEvent>(program);
            REQUIRE(!starts.empty() && std::holds_alternative<no::TrailActive>(starts.back().after));
            near(std::get<no::TrailActive>(starts.back().after).best_at_trigger, program.at(2));
        }
    });
}

// Sent in the closing calculation of bar 2 or in the hook at the open of bar 3.
// The smaller bars of bar 3 stand still: their open alone trades the order.
void first_smaller_open_decides() {
    struct Sent { bool closes; char kind; double level; bool above, below; };
    const Sent orders[]{
        {false, 'm', 0, true, true},   {true, 'm', 0, true, true},
        {false, 's', 3, true, false},  {false, 's', 2.5, true, false}, {false, 's', 2, true, false},
        {false, 'l', 2, false, true},  {false, 'l', 1.5, false, true},
        {true, 's', 2, false, true},   {true, 's', 1.5, false, true},  {true, 'l', 2.5, true, false}};
    each_way([&](double side, Way way) {
        for (const Sent& sent : orders) for (const double first : {3., 1.})
            for (const double open : {2., first, 5., -1.}) for (const bool hook : {true, false}) {
                const auto send = [&sent](Program& p) {
                    no::Trigger trigger = no::Market{};
                    if (sent.kind == 's') trigger = no::Stop{p.at(sent.level)};
                    if (sent.kind == 'l') trigger = no::Limit{p.at(sent.level)};
                    if (sent.closes) p.send(flat(), "order", trigger);
                    else p.trade(1, "order", trigger);
                };
                Program program(side, sent.closes);
                if (hook) program.at_open = [send](Program& p, int bar) { if (bar == 3) send(p); };
                else program.at_close = send;
                Course course{2, {first, first, first, first}, way};
                course.next_open = open;
                const bool trades = first > 2 ? sent.above : sent.below;
                std::vector<Trade> expected;
                if (sent.closes) expected.push_back(entry);
                if (trades) expected.push_back({"order", 3, first, sent.closes ? 1. : 0., sent.closes ? 0. : 1.});
                play(program, course, expected, sent.closes != trades, !trades);
            }
    });
}

// The hook, the bar so far and the first calculation have the first smaller open.
// An order that the hook executes at once trades there.
void hook_and_first_calculation() {
    each_way([](double side, Way way) {
        for (const double first : {1., -1.}) for (const double open : {0., first, 6., -6.}) {
            Program program(side, false);
            int looks = 0;
            const auto look = [&looks, first](Program& p) {
                ++looks;
                near(p.quote(), p.at(first));
                near(p.current_partial_bar().value().open, p.at(first));
            };
            program.at_open = [look](Program& p, int bar) {
                if (bar != 3) return;
                look(p);
                apply(p, put(p, tx(p.side, "at once")));
            };
            program.at_first_price = look;
            Course course{2, {first, first, first, first}, way};
            course.next_open = open;
            play(program, course, {{"at once", 3, first, 0, 1}}, 1);
            CHECK(looks == 2);
        }
    });
}

// A loss, a drawdown or a lack of margin at the chart's own open alone is none.
// One unit is held from 0. The limits are 6. At -8 the 30 of the account are 22,
// less than a quarter of the value on either side.
void account_does_not_look_at_the_chart_open() {
    each_way([](double side, Way way) {
        for (const int kind : {0, 1, 2}) for (const double open : {1., -8.}) {
            Program program(side);
            Course course{2, {1, 1, 1, 1}, way};
            course.next_open = open;
            course.account = [kind](NativeRunSpec& setup) {
                if (kind == 2) {
                    setup.initial_capital = 30;
                    setup.margin = NativeMarginModel{.25, .25, .25, .25, 1};
                    return;
                }
                auto& limits = setup.risk.emplace();
                (kind ? limits.max_drawdown : limits.max_intraday_loss) = NativeLossLimit{6, false};
                limits.action = NativeRiskAction::FlattenAndBlock;
            };
            play(program, course, {entry}, 1);
            CHECK(!program.native_risk_state().blocked);
        }
    });
}

// The hook at the open buys at the first smaller open. The answer to the fill
// at the last smaller close waits for the next bar's.
void both_ends_of_one_bar() {
    each_way([](double side, Way way) {
        for (const double open : {0., 1., -1.}) for (const double close : {2., 3., -3.}) {
            Program program(side, false);
            program.at_open = [](Program& p, int bar) {
                if (bar != 2) return;
                p.trade(1, "first");
                p.trade(1, "second", no::StopLimit{p.at(4), p.at(2)});
            };
            program.on_fill("second", [](Program& p) { p.send(flat(), "close"); });
            Course course{close, {1, 1, 1, 1}, way};
            course.open = open;
            course.next_open = 5;
            play(program, course, {{"first", 2, 0, 0, 1}, {"second", 2, 2, 0, 1}, {"close", 3, 1, 2, 0}}, 0);
        }
    });
}

// "The day's first test or fill sets it: the open is tested before its orders
// trade." (native_run_spec.hpp). That open is the first smaller one.
void day_of_a_limit_opens_with_the_smaller_bars() {
    struct Day { double limit, first, last; bool reached; };
    each_way([](double side, Way way) {
        for (const Day& day : {Day{5, 10, 4, true}, Day{5, -8, -12, false}, Day{6, -4, -8, false}})
            for (const double open : {0., day.first}) {
                Program program(side);
                Course course{2, {day.first, day.first, day.last, day.last}, way};
                course.loss = day.limit;
                course.next_open = open;
                course.next_day = true;
                std::vector<Trade> expected{entry};
                if (day.reached) expected.push_back({"__kernel_risk__", 3, day.last, 1, 0});
                play(program, course, expected, !day.reached);
                near(program.native_risk_state().day_open_equity, 10000 + day.first);
            }
    });
}

void market_order_waits_for_the_opening() {
    each_way([](double side, Way way) {
        for (const double close : {2., 3., -3.}) {
            const Course course{close, {1, 1, 1, 1}, way};
            Program closes(side), turns(side), adds(side);
            closes.after_last = [](Program& p) { p.send(flat(), "close"); };
            turns.after_last = [](Program& p) { p.turn(); };
            adds.after_last = [](Program& p) { p.trade(1, "add"); };
            play(closes, course, {entry, {"close", 3, 1, 1, 0}}, 0);
            play(turns, course, {entry, {"turn", 3, 1, 1, -1}}, -1);
            play(adds, course, {entry, {"add", 3, 1, 0, 1}}, 2);
        }
    });
}

// The first order trades on the way at 3, or at the last smaller close.
void answer_to_a_fill_waits_for_the_opening() {
    for (const double side : {1., -1.}) for (const bool on_the_way : {true, false})
        for (const double close : {2., 3., -3.}) {
            Program program(side);
            program.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
                const auto& label = fill.request().label;
                if (label == "entry")
                    program.trade(1, "first", on_the_way
                        ? no::Trigger{no::Stop{program.at(3)}}
                        : no::Trigger{no::StopLimit{program.at(4), program.at(2)}});
                if (label == "first") program.send(flat(), "close");
            };
            play(program, {close, {1, 1, 1, 1}},
                 {entry, {"first", 2, on_the_way ? 3. : 2., 0, 1}, {"close", 3, 1, 2, 0}}, 0);
        }
}

// A run that trades after its calculation has a round for market orders at the
// chart's close. The next opening, at 1, doesn't reach the stop at -2.
void round_after_the_calculation() {
    each_way([](double side, Way way) {
        for (const bool market : {true, false}) for (const double close : {2., -3.}) {
            Program program(side);
            program.after_last = [market](Program& p) {
                p.send(flat(), "close", market ? no::Trigger{no::Market{}} : no::Trigger{no::Stop{p.at(-2)}});
            };
            // expectation corrected: the stop traded at the chart's close of -3 -> it works
            // on, because "Behind a bar's closing calculation only market orders trade: an
            // order at a price has its first turn at the next opening"
            // (docs/pages/native-engine.md), as in version 1.16.0.
            std::vector<Trade> trades{{"entry", 1, 0, 0, 1}};
            if (market) trades.push_back({"close", 2, close, 1, 0});
            const auto fills = play(program, {close, {1, 1, 1, 1}, way, NativeCloseExecution::AfterCalculation},
                                    trades, !market, !market);
            CHECK(program.held == 1);
            CHECK(fills.back().cursor.point.provenance == NativePriceProvenance::AfterCalculationClose);
        }
    });
}

// A loss that only the chart's close shows closes the position at that price.
void account_looks_at_the_chart_close() {
    each_way([](double side, Way way) {
        Program program(side);
        play(program, {-3, {1, 1, 1, 1}, way, NativeCloseExecution::NextEligiblePoint, 2.5},
             {entry, {"__kernel_risk__", 2, -3, 1, 0}}, 0);
    });
}

// A margin call that waits for its turn: "Where the last smaller bar closes at another price than
// the chart, the account looks at both, and a call that either of them brings trades at the
// chart's close" (the same page). One unit from 0 and one from 4 are held, half of their worth is
// required, and a call sells four times what is missing.
//   long, 101.25 of money:  .75 / 51 at 102, nothing at 103, 1.75 / 50.5 at 101
//   short, 97.25 of money:  .75 / 49 at 98, nothing at 97, 3.75 / 49.5 at 99
// So the call of the smaller close trades at a chart's close of 3. At one of 1 the next call takes
// its place.
void waiting_call_of_the_last_smaller_close() {
    each_way([](double side, Way way) {
        for (const bool recovers : {true, false}) {
            Program program(side);
            program.after_first = [](Program& p) { p.trade(1, "more", no::Stop{p.at(4)}); };
            Course course{recovers ? 3. : 1., {4, 4, 4, 4}, way};
            course.account = [side](NativeRunSpec& run) {
                run.initial_capital = side > 0 ? 101.25 : 97.25;
                run.margin = NativeMarginModel{0, 0, .5, .5, 4};
                run.order_rules.account_closes_wait = true;
            };
            const double units = side > 0 ? (recovers ? .05882352 : .13861386)
                                          : (recovers ? .06122448 : .3030303);
            play(program, course,
                 {entry, {"more", 2, 4, 0, 1},
                  {recovers ? "Margin call 0" : "Margin call 1", 2, course.close, units, 0}}, 2 - units);
        }
    });
}

} // namespace

int main() {
    test("the turn and the stop behind it", turn_and_the_stop_behind_it);
    test("a price that the chart's close alone reaches", price_that_the_chart_close_alone_reaches);
    test("a trailing stop does not follow the chart", trailing_stop_does_not_follow_the_chart);
    test("the round after the calculation moves no trail", round_after_the_calculation_moves_no_trail);
    test("a roster left in the closing calculation", roster_left_in_the_closing_calculation);
    test("a roster that is empty on the last way", roster_empty_on_the_last_way);
    test("the last smaller close moves a trail", last_smaller_close_moves_a_trail);
    test("the first smaller open decides", first_smaller_open_decides);
    test("the hook and the first calculation", hook_and_first_calculation);
    test("the account does not look at the chart's open", account_does_not_look_at_the_chart_open);
    test("both ends of one bar", both_ends_of_one_bar);
    test("the day of a limit opens with the smaller bars", day_of_a_limit_opens_with_the_smaller_bars);
    test("a market order waits for the opening", market_order_waits_for_the_opening);
    test("an answer to a fill waits for the opening", answer_to_a_fill_waits_for_the_opening);
    test("the round after the calculation", round_after_the_calculation);
    test("the account looks at the chart's close", account_looks_at_the_chart_close);
    test("a waiting call of the last smaller close", waiting_call_of_the_last_smaller_close);
    std::printf("test_native_last_smaller_bar: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
