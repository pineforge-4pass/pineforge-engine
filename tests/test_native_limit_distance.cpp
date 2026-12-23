// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"
#include <pineforge/run_failure.hpp>

#include <vector>

using namespace r4_test;

namespace {

// Offsets from 100: way = 1 is a long, -1 its mirror.
double price_at(int way, double offset) { return 100 + way * offset; }

Bar bar(int way, int minute, double open, double best, double worst, double close) {
    const double one = price_at(way, best), two = price_at(way, worst);
    return {price_at(way, open), std::max(one, two), std::min(one, two), price_at(way, close),
            1, T + int64_t(minute) * 60000};
}

// Two ticks of 0.25 are asked of a plain limit: a buy at 100 needs 99.50, a sale at
// 100 needs 100.50. "A run that has neither smaller bars nor a made path asks the distance
// at every price but a bar's opening: on its way, and at every print, the first of a bar
// too. An opening that has reached the limit trades it at that price, also in a bar
// without a print." "A crossing books the limit price."
// (native_run_spec.hpp, limit_fill_penetration_ticks)
NativeRunSpec two_ticks(const char* key) {
    auto setup = spec(key);
    setup.price_tick = 0.25;
    setup.limit_fill_penetration_ticks = 2;
    return setup;
}

no::Request priced(no::Request request, double price) {
    request.trigger = no::Limit{price};
    return request;
}

// Calls `opening` in the hook of each bar's opening.
struct OpenHost : Host {
    std::function<void(Host&)> opening;
    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        enter();
        if (opening) opening(*this);
        --depth;
    }
};

no::ExecutionAppliedEvent last_fill(Host& host, const NativeRunSpec& setup,
                                    const std::vector<Bar>& bars, std::size_t count) {
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == count);
    return fills.back();
}

// One is held from 100, its target stands at 103 (97). The next bar opens there and
// turns: the opening has reached the target and trades it.
// expectation corrected: bar 2's way -> bar 1's opening, as in version 1.16.0, at 103 (97)
// both times, because an opening is not asked for the distance.
// A run can ask for it there: "a limit needs its extra ticks at the opening of a bar, too"
// (NativeOrderRules::limit_distance_at_opening). Then the way of the bar after it brings
// them, at 103.50 (96.50), and it books the limit price as well.
void target_at_an_opening(int way, bool asked) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(way)));
        put(h, priced(flat("target"), price_at(way, 3)));
    };
    auto setup = two_ticks("target at an opening");
    setup.order_rules.limit_distance_at_opening = asked;
    const auto fill = last_fill(host, setup, {bar(way, 0, 0, 0, 0, 0), bar(way, 1, 3, 3, 1, 2),
                                              bar(way, 2, 2, 3.5, 1, 2)}, 2);
    CHECK(fill.request().label == "target");
    CHECK(fill.interval_index() == (asked ? 2 : 1));
    CHECK((fill.cursor.point.path_phase == NativePathPhase::Open) == !asked);
    near(fill.resolved_price, price_at(way, 3));
    CHECK(host.physical_position().signed_units == 0);
}

// The limit stands at 100. The way of the next bar comes to 99.75 (100.25), one tick
// short of the distance. The bar after it opens at that price and trades it there.
void opening_after_a_short_way(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations == 1) put(h, priced(tx(way), 100));
    };
    const auto fill = last_fill(host, two_ticks("opening after a short way"),
                                {bar(way, 0, 1, 1, 1, 1), bar(way, 1, 1, 1, -0.25, -0.25),
                                 bar(way, 2, -0.25, 0.5, -0.25, 0)}, 1);
    CHECK(fill.interval_index() == 2);
    near(fill.resolved_price, price_at(way, -0.25));
}

// The next bar opens at 100. "What is sent at an opening, in its hook say, meets that
// price as the first of the way": the distance is asked. The limit at 100.50 (99.50) has
// it there and trades at 100. The one at 100.25 (99.75) needs 99.75 (100.25): the way gets
// there, and books the limit price.
void sent_at_an_opening(int way) {
    OpenHost host;
    host.opening = [way](Host& h) {
        if (h.calculations != 1) return;
        put(h, priced(tx(way, "far enough"), price_at(way, 0.5)));
        put(h, priced(tx(way, "one short"), price_at(way, 0.25)));
    };
    last_fill(host, two_ticks("sent at an opening"),
              {bar(way, 0, 0, 0, 0, 0), bar(way, 1, 0, 0.5, -0.25, 0)}, 2);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills[0].request().label == "far enough");
    near(fills[0].resolved_price, 100);
    CHECK(fills[1].request().label == "one short");
    near(fills[1].resolved_price, price_at(way, 0.25));
}

// Two ticks of 1 are asked. The bar turns at 98 (102), and what the program calculates there sends
// a limit at 100. "In a native run a stretch of the way that begins exactly at the trigger books
// the price here too" (order-machine.md): 98 (102). With `order_rules.limit_level_at_start` the
// limit trades at its own price.
void sent_at_a_corner(int way, bool own) {
    Host host;
    bool sent = false;
    host.calculation = [way, &sent](Host& h) {
        const auto here = h.current_execution_point();
        if (sent || !here || here->price != price_at(way, -2)) return;
        sent = true;
        put(h, priced(tx(way), 100));
    };
    auto setup = two_ticks("sent at a corner");
    setup.price_tick = 1;
    setup.calculation = NativeCalculationTrigger::EachPoint;
    setup.order_rules.limit_level_at_start = own;
    const auto fill = last_fill(host, setup, {bar(way, 0, 1, 1, 1, 1), bar(way, 1, 1, 5, -2, 4)}, 1);
    CHECK(fill.interval_index() == 1);
    near(fill.resolved_price, own ? 100 : price_at(way, -2));
}

// A purchase (sale) at the market with a target for its lot at 99.75 (100.25). The next
// bar opens at 100, one tick past the target, and goes the other way. Sent at the
// calculation before, both trade at the opening. Sent in its hook the target is asked for
// the distance, 100.25 (99.75), and stays.
void child_at_an_opening(int way, bool in_the_hook) {
    OpenHost host;
    const auto send = [way](Host& h) {
        if (h.calculations != 1) return;
        const auto entry = put(h, tx(way));
        auto target = priced({no::Reduce{no::OwnerOpenedUnits{}}, "target", ""}, price_at(way, -0.25));
        target.owner = no::WaitForApplied{entry};
        put(h, target);
    };
    (in_the_hook ? host.opening : host.calculation) = send;
    auto setup = two_ticks("child at an opening");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    const auto fill = last_fill(host, setup, {bar(way, 0, 0, 0, 0, 0), bar(way, 1, 0, 0, -1, -1)},
                                in_the_hook ? 1 : 2);
    CHECK(fill.request().label == (in_the_hook ? "open" : "target"));
    CHECK(fill.interval_index() == 1);
    CHECK(fill.cursor.point.path_phase == NativePathPhase::Open);
    near(fill.resolved_price, 100);
    CHECK(host.physical_position().signed_units == (in_the_hook ? way : 0));
}

// The limit stands at 100. The second smaller bar of the next bar comes from 101 (99) to
// it and turns: on smaller bars a touch is enough.
// expectation corrected: bar 2 -> bar 1, as in version 1.16.0, at 100 both times, because
// a run on smaller bars is not asked for the distance.
// A run can ask for it there: "a limit needs its extra ticks also in a run with smaller bars"
// (NativeOrderRules::limit_distance_with_smaller_bars). Then the last smaller bar brings
// them, at 99.50 (100.50), and it books the limit price as well.
void touch_on_a_smaller_bar(int way, bool asked) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations == 1) put(h, priced(tx(way), 100));
    };
    auto setup = two_ticks("touch on a smaller bar");
    setup.order_rules.limit_distance_with_smaller_bars = asked;
    setup.input_tf = setup.script_tf = "2";
    IntrabarPath::lower_tf lower;
    lower.tf = "1";
    lower.bars = {bar(way, 0, 1, 1, 1, 1), bar(way, 1, 1, 1, 1, 1),
                  bar(way, 2, 1, 1.5, 0.75, 1), bar(way, 3, 1, 1.25, 0, 1),
                  bar(way, 4, 1, 1.25, 0.5, 1), bar(way, 5, 1, 1.25, -0.5, 1)};
    setup.intrabar.value = lower;
    const auto fill = last_fill(host, setup, {bar(way, 0, 1, 1, 1, 1), bar(way, 2, 1, 1.5, 0, 1),
                                              bar(way, 4, 1, 1.25, -0.5, 1)}, 1);
    CHECK(fill.interval_index() == (asked ? 2 : 1));
    near(fill.resolved_price, 100);
}

// The same on a made path, whose prints have no way between them. The next bar's are 101,
// 101.50, 100 and 101 (99, 98.50, 100 and 99), and the one at 100 is a touch. Only the first
// is an opening, so a run that asks for the distance "also in a run with smaller bars or a
// made path" passes this touch by. The bar after it has a print at 99.50 (100.50). There the
// limit trades, at the price of that print.
void touch_on_a_made_path(int way, bool asked) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations == 1) put(h, priced(tx(way), 100));
    };
    auto setup = two_ticks("touch on a made path");
    setup.order_rules.limit_distance_with_smaller_bars = asked;
    setup.intrabar.value = IntrabarPath::synthesized{};
    const auto fill = last_fill(host, setup, {bar(way, 0, 1, 1, 1, 1), bar(way, 1, 1, 1.5, 0, 1),
                                              bar(way, 2, 1, 1.25, -0.5, 1)}, 1);
    CHECK(fill.interval_index() == (asked ? 2 : 1));
    near(fill.resolved_price, price_at(way, asked ? -0.5 : 0));
}

// A run on ticks. The limit stands at 100. The minute opens with a print at 101 (99). The
// next print, at 99.75 (100.25), is one tick past the limit, one short of the distance. The
// one at 99.50 (100.50) has it. "A later print that jumps over the limit fills it at the
// limit's own price" (native-engine.md).
// expectation corrected: the print at 99.75 (100.25) -> the one at 99.50 (100.50), where
// version 1.16.0 trades as well, because every print is asked for the distance.
void print_past_a_limit(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations == 1) put(h, priced(tx(way), 100));
    };
    REQUIRE(host.configure_native(two_ticks("print past a limit")).status == NativeSetupStatus::Applied);
    const Bar warm = bar(way, 0, 1, 1, 1, 1);
    REQUIRE(host.stream_begin(&warm, 1, "1", "1"));
    REQUIRE(host.stream_push_tick({T + 61000, 1, price_at(way, 1), 1}));
    REQUIRE(host.stream_push_tick({T + 62000, 2, price_at(way, -0.25), 1}));
    CHECK(events<no::ExecutionAppliedEvent>(host).empty());
    REQUIRE(host.stream_push_tick({T + 63000, 3, price_at(way, -0.5), 1}));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].interval_index() == 1);
    near(fills[0].resolved_price, 100);
    REQUIRE(host.stream_end(false));
}

// A run on ticks. The print at 99.25 (100.75) has the distance, and the limit at 100 trades
// at its own price. No way leads from there to the print: the stop of its lot, at 99.75
// (100.25), has that print itself for a price, or the next one if it does not see the print
// that armed it.
void stop_behind_a_limit(int way) {
    for (const auto first : {no::NativeArmFirstMatch::AtArmPrint, no::NativeArmFirstMatch::AfterArmPrint}) {
        Host host;
        host.calculation = [way, first](Host& h) {
            if (h.calculations != 1) return;
            const auto entry = put(h, priced(tx(way), 100));
            no::Request stop{no::Reduce{no::OwnerOpenedUnits{}}, "stop", "", no::Stop{price_at(way, -0.25)}};
            stop.owner = no::WaitForApplied{entry, no::NativeArmVisibility::Working, first};
            put(h, stop);
        };
        REQUIRE(host.configure_native(two_ticks("stop behind a limit")).status == NativeSetupStatus::Applied);
        const Bar warm = bar(way, 0, 1, 1, 1, 1);
        REQUIRE(host.stream_begin(&warm, 1, "1", "1"));
        REQUIRE(host.stream_push_tick({T + 61000, 1, price_at(way, 1), 1}));
        REQUIRE(host.stream_push_tick({T + 62000, 2, price_at(way, -0.75), 1}));
        REQUIRE(host.stream_push_tick({T + 63000, 3, price_at(way, -0.5), 1}));
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 2);
        near(fills[0].resolved_price, 100);
        CHECK(fills[1].request().label == "stop");
        near(fills[1].resolved_price, price_at(way, first == no::NativeArmFirstMatch::AtArmPrint ? -0.75 : -0.5));
        REQUIRE(host.stream_end(false));
    }
}

// A run on ticks. The limit stands at 100. The minute's print, at 99.75 (100.25), is one
// short of the distance. The next minute has no print and opens at that last price. "An
// opening that has reached the limit trades it at that price, also in a bar without a
// print."
// expectation corrected: the print at 99.50 (100.50) in the minute after it -> the opening
// of the minute without a print, at 99.75 (100.25), as in version 1.16.0.
void minute_without_a_print(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations == 1) put(h, priced(tx(way), 100));
    };
    auto setup = two_ticks("minute without a print");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar warm = bar(way, 0, 1, 1, 1, 1);
    REQUIRE(host.stream_begin(&warm, 1, "1", "1"));
    REQUIRE(host.stream_push_tick({T + 61000, 1, price_at(way, -0.25), 1}));
    REQUIRE(host.stream_advance_time(T + 180000));
    CHECK(host.calculations == 3); // the warm bar, the print's minute and the one without
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].interval_index() == 2);
    near(fills[0].resolved_price, price_at(way, -0.25));
    REQUIRE(host.stream_end(false));
}

// The stop at 102 (98) is met on the second bar. The limit at 101 (99) then waits,
// and the third bar comes back to it. "Not asked ... of a stop-limit": a touch is enough.
void touch_after_a_stop(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        auto entry = tx(way);
        entry.trigger = no::StopLimit{price_at(way, 2), price_at(way, 1)};
        put(h, entry);
    };
    const auto fill = last_fill(host, two_ticks("touch after a stop"),
                                {bar(way, 0, 1.5, 1.5, 1.5, 1.5), bar(way, 1, 1.5, 3, 1.25, 2),
                                 bar(way, 2, 2, 2.5, 1, 2)}, 1);
    CHECK(fill.interval_index() == 2);
    near(fill.resolved_price, price_at(way, 1));
}

// Three ticks of 1 from here on: a buy at 100 needs 97, a sale at 100 needs 103. "Behind the
// fill of a limit that needs `limit_fill_penetration_ticks` the way goes on from the limit's
// level, at which it has traded" (native-engine.md). The second bar goes from 105 (95)
// straight to its worst price.
NativeRunSpec three_ticks(const char* key) {
    auto setup = spec(key);
    setup.price_tick = 1;
    setup.limit_fill_penetration_ticks = 3;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

struct Due {
    const char* label;
    double offset; // from 100
    int interval = 1;
};

// The fills of a run, in their order.
void fills_are(Host& host, const NativeRunSpec& setup, int way, const std::vector<Bar>& bars,
               const std::vector<Due>& due) {
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.run(bars.data(), int(bars.size()));
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == due.size());
    for (std::size_t i = 0; i < due.size(); ++i) {
        CHECK(fills[i].request().label == due[i].label);
        CHECK(fills[i].interval_index() == due[i].interval);
        near(fills[i].resolved_price, price_at(way, due[i].offset));
    }
}

no::Request one_of(const no::RequestHandle& entry, const char* label, no::Trigger trigger,
                   no::NativeArmFirstMatch first = no::NativeArmFirstMatch::AtArmPrint) {
    auto child = reduce(1, label);
    child.trigger = std::move(trigger);
    child.owner = no::WaitForApplied{entry, no::NativeArmVisibility::Working, first};
    return child;
}

// A touch is enough for this limit.
no::Trigger touched(double price) { return no::Limit{price, false, true}; }

// The close of a roster takes all that is held of it.
struct RosterHost : Host {
    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = Host::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = facts.scope_exposure_units;
        return terms;
    }
};

no::Request roster_close(const no::CohortHandle& roster, const char* label, no::Trigger trigger) {
    no::Request close{no::HostSized{no::HostSizedKind::Close, std::nullopt}, label, ""};
    close.trigger = std::move(trigger);
    close.owner = no::BindCohort{roster};
    return close;
}

// Four are bought (sold) at 100, and each of its children closes one. The way goes on from
// 100: at 100 - 1 = 99 (101) it meets the stop there and the trail with a distance of 1, at
// 98 (102) the other stop, at 100 - 4 = 96 (104) the trail with a distance of 4. If it turns
// at 97 (103), the place that the limit needs, it doesn't come to the last one.
void children_of_a_limit(int way, no::NativeArmFirstMatch first, bool turns) {
    Host host;
    host.calculation = [way, first](Host& h) {
        if (h.calculations != 1) return;
        const auto entry = put(h, priced(tx(4 * way, "entry"), 100));
        put(h, one_of(entry, "stop at 98", no::Stop{price_at(way, -2)}, first));
        put(h, one_of(entry, "stop at 99", no::Stop{price_at(way, -1)}, first));
        put(h, one_of(entry, "trail of 1", no::Trail{1}, first));
        put(h, one_of(entry, "trail of 4", no::Trail{4}, first));
    };
    std::vector<Due> due{{"entry", 0}, {"stop at 99", -1}, {"trail of 1", -1}, {"stop at 98", -2}};
    if (!turns) due.push_back({"trail of 4", -4});
    fills_are(host, three_ticks("children of a limit"), way,
              {bar(way, 0, 5, 5, 5, 5), turns ? bar(way, 1, 5, 5, -3, 1) : bar(way, 1, 5, 5, -7, -7)}, due);
    CHECK(host.physical_position().signed_units == (turns ? way : 0));
}

// Two limits at 100, each with a stop. Both trade where the way comes to 97 (103), and then it
// goes on from 100 for what the two have brought: to the stop at 99 (101) and to the other one
// at 98 (102).
void two_limits_at_one_place(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        const auto first = put(h, priced(tx(way, "first"), 100));
        const auto second = put(h, priced(tx(way, "second"), 100));
        put(h, one_of(first, "its stop", no::Stop{price_at(way, -1)}));
        put(h, one_of(second, "the other's stop", no::Stop{price_at(way, -2)}));
    };
    fills_are(host, three_ticks("two limits at one place"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -7, -7)},
              {{"first", 0}, {"second", 0}, {"its stop", -1}, {"the other's stop", -2}});
}

// Three are sold (bought) at 105 (95). A stop sells (buys) a fourth at 97 (103), the place where
// two limits at 100 have their turn. The limits trade one after the other. A stop sent before
// them trades before them, and one sent between them where the way comes to 97 (103) again. Its
// own stop at 99 (101) never sees the way from 100: it closes where the last bar comes back.
void stop_at_that_place(int way, bool before) {
    Host host;
    host.calculation = [way, before](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(-3 * way, "held")));
        const auto fourth = [&] {
            auto stop = tx(-way, "fourth");
            stop.trigger = no::Stop{price_at(way, -3)};
            put(h, one_of(put(h, stop), "its stop", no::Stop{price_at(way, -1)}));
        };
        if (before) fourth();
        put(h, priced(reduce(1, "first"), 100));
        if (!before) fourth();
        put(h, priced(reduce(1, "second"), 100));
    };
    std::vector<Due> due{{"held", 5, 0}, {"first", 0}, {"second", 0}, {"its stop", -1, 2}};
    due.insert(due.begin() + (before ? 1 : 3), Due{"fourth", -3});
    fills_are(host, three_ticks("a stop at that place"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -7, -7), bar(way, 2, -7, 0, -7, 0)}, due);
}

// A stop at 98 (102) stands for a roster that has no lot yet. The limit buys its first one at
// 100, so the stop goes on from there as well.
void stop_that_waited_for_the_lot(int way) {
    RosterHost host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        const auto roster = h.cohort_open();
        put(h, roster_close(roster, "stop", no::Stop{price_at(way, -2)}));
        h.cohort_add(roster, put(h, priced(tx(way, "entry"), 100)));
    };
    fills_are(host, three_ticks("a stop that waited for the lot"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -7, -7)}, {{"entry", 0}, {"stop", -2}});
}

// A program sends the same limit again when it hears of its fill. The way has been at 97 (103)
// already, so this limit isn't met on it once more. "Each stretch begins with a look at its
// first price: an order at a price that was sent before the stretch began trades there if
// that price has reached it" (native-engine.md): it trades at the corner, at 93 (107).
void sent_again_at_its_fill(int way) {
    Host host;
    const auto bid = priced(tx(way, "limit"), 100);
    host.calculation = [bid](Host& h) {
        if (h.calculations == 1) put(h, bid);
    };
    host.notification = [bid](Host& h, const no::ExecutionAppliedEvent&) {
        if (h.notified.size() == 1) put(h, bid);
    };
    fills_are(host, three_ticks("sent again at its fill"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -7, -6)}, {{"limit", 0}, {"limit", -7}});
}

// One is bought (sold) at 98 (102) on the way, and in that notice the program sends a limit at
// 101 (99), which needs just this price. It isn't traded where it was sent. The other limit then
// trades at 97 (103), and neither that round nor the way from 100 is one for it: it trades at
// the corner as well, at 93 (107).
void sent_at_its_own_place(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        auto early = tx(way, "early");
        early.trigger = touched(price_at(way, -2));
        put(h, early);
        put(h, priced(tx(way, "limit"), 100));
    };
    host.notification = [way](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label == "early") put(h, priced(tx(way, "late"), price_at(way, 1)));
    };
    fills_are(host, three_ticks("sent at its own place"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -7, -6)},
              {{"early", -2}, {"limit", 0}, {"late", -7}});
}

// The way goes up from 93 (down from 107). One is bought (sold) at 94 (106) on it, and in that
// notice the program sends a limit at 100. The price is past the 97 (103) that it needs, and the
// way leads back there. "A limit that needs `limit_fill_penetration_ticks` is met on a way back
// only where that way ends" (native-engine.md): it isn't met where another stop halts the way at
// 97 (103), and trades at the next opening, 96 (104). If the way ends at 97 (103), it trades there
// at its own price. Version 1.16.0 does both.
void sent_on_a_way_back(int way, bool ends_there) {
    Host host;
    host.calculation = [way, ends_there](Host& h) {
        if (h.calculations != 1) return;
        const auto stop = [&](const char* label, double offset) {
            auto entry = tx(way, label);
            entry.trigger = no::Stop{price_at(way, offset)};
            put(h, entry);
        };
        stop("early", -6);
        if (!ends_there) stop("stop", -3);
    };
    host.notification = [way](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label == "early") put(h, priced(tx(way, "limit"), 100));
    };
    std::vector<Due> due{{"early", -6}, {"limit", 0}};
    if (!ends_there) due = {{"early", -6}, {"stop", -3}, {"limit", -4, 2}};
    const double end = ends_there ? -3 : 3;
    fills_are(host, three_ticks("sent on a way back"), way,
              {bar(way, 0, -7, -7, -7, -7), bar(way, 1, -7, end, -7, end), bar(way, 2, -4, -4, -4, -4)}, due);
}

// Ticks of 0.25, one of them asked. On the trigger grid a buy at 100 is met where the price
// has come to the tick 99.75, but the way goes on from 100 as it was written: a trail with a
// distance of one tick sells at 100 - 0.25 (buys at 100 + 0.25).
void trail_on_the_trigger_grid(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        const auto entry = put(h, priced(tx(way, "entry"), 100));
        put(h, one_of(entry, "trail", no::Trail{0.25}));
    };
    auto setup = three_ticks("a trail on the trigger grid");
    setup.price_tick = 0.25;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    setup.limit_fill_penetration_ticks = 1;
    fills_are(host, setup, way, {bar(way, 0, 1, 1, 1, 1), bar(way, 1, 1, 1, -0.5, -0.5)},
              {{"entry", 0}, {"trail", -0.25}});
}

// In the notice of a limit's fill: its trail is replaced and keeps what it has seen.
void replace_trail(Host& h, const no::RequestHandle& trail, const no::Request& request) {
    no::ReplaceOptions options;
    options.retain_trigger_state = true;
    REQUIRE(h.replace(trail, request, options).successor);
}

// Three are sold (bought) at 105 (95) at once. The limit at 100 takes back the first of them,
// and what the program sends in its notice, a limit at 99 (101) for which a touch is enough,
// goes on from 100. That is the best price of the running trail in this notice: "on a bar's
// way the price at which the order trades" (native-engine.md). But the trail had its turns up
// to 97 (103) before. So the way back to 100 is none for it, and it trades where the last bar
// comes back from its best price: 93 + 1 (107 - 1). So does one that replaces it there.
void who_stood_there_before(int way, bool replaced) {
    Host host;
    auto follows = reduce(1, "trail");
    follows.trigger = no::Trail{1};
    no::RequestHandle trail;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(-3 * way, "held")));
        put(h, priced(reduce(1, "limit"), 100));
        trail = put(h, follows);
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label != "limit") return;
        const auto state = h.trail_state(trail);
        REQUIRE(state && state->activated);
        near(state->best_price, 100);
        auto next = reduce(1, "sent at the fill");
        next.trigger = touched(price_at(way, -1));
        put(h, next);
        if (replaced) replace_trail(h, trail, follows);
    };
    fills_are(host, three_ticks("who stood there before"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -7, -7), bar(way, 2, -7, -5, -7, -5)},
              {{"held", 5, 0}, {"limit", 0}, {"sent at the fill", -1}, {"trail", -6, 2}});
}

// One is bought (sold) at 98 (102) on the way, and its target at 99 (101) waits for the way
// back. Then the limit at 100 trades, and the way that goes on from there is none for the
// target. The next bar comes up (down) to it.
void target_that_stood_there(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        auto early = tx(way, "early");
        early.trigger = touched(price_at(way, -2));
        put(h, one_of(put(h, early), "target", touched(price_at(way, -1))));
        put(h, priced(tx(way, "limit"), 100));
    };
    fills_are(host, three_ticks("a target that stood there"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -7, -7), bar(way, 2, -7, 0, -7, 0)},
              {{"early", -2}, {"limit", 0}, {"target", -1, 2}});
}

// Two are held from 98 (102), and a trail of 1.5 follows. The limit is sent where the next bar
// opens, at 98 (102) as well. That way comes no farther back than 99 (101) before it goes to
// 97 (103), where the limit trades at its price of 100. The trail's stop at 98 + 1.5 = 99.5
// (100.5) lies between the two, but no price has been there. It trades where the last bar
// comes back to 93 + 1.5 (107 - 1.5), and so does one that replaces it at that fill.
void way_from_inside_the_limit(int way, bool replaced) {
    OpenHost host;
    auto follows = reduce(1, "trail");
    follows.trigger = no::Trail{1.5};
    no::RequestHandle trail;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(-2 * way, "held")));
        trail = put(h, follows);
    };
    host.opening = [&](Host& h) {
        if (h.calculations == 1) put(h, priced(reduce(1, "limit"), 100));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (replaced && fill.request().label == "limit") replace_trail(h, trail, follows);
    };
    fills_are(host, three_ticks("a way from inside the limit"), way,
              {bar(way, 0, -2, -2, -2, -2), bar(way, 1, -2, -1, -7, -7), bar(way, 2, -7, -5, -7, -5)},
              {{"held", -2, 0}, {"limit", 0}, {"trail", -5.5, 2}});
}

// The same way with one bought (sold) at 98 (102) and a trail of 4. The best price that it has
// seen is 99 (101), not the limit's 100, also when the program sends an order in the notice of
// that fill and the orders look at 100 again. So it closes at 99 - 4 (101 + 4).
void best_price_inside_the_limit(int way) {
    OpenHost host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(way, "held")));
        auto follows = reduce(1, "trail");
        follows.trigger = no::Trail{4};
        put(h, follows);
    };
    host.opening = [way](Host& h) {
        if (h.calculations == 1) put(h, priced(tx(way, "limit"), 100));
    };
    host.notification = [way](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label == "limit") put(h, priced(tx(way, "far away"), price_at(way, -50)));
    };
    fills_are(host, three_ticks("a best price inside the limit"), way,
              {bar(way, 0, -2, -2, -2, -2), bar(way, 1, -2, -1, -7, -7)},
              {{"held", -2, 0}, {"limit", 0}, {"trail", -5}});
}

// Three are sold (bought) at 105 (95), and the next bar goes to 90 (110) and comes back. "A stop
// that `best_seed` or a replacement puts beyond the price is met at once, on any way"
// (native-engine.md). In the notice of the limit's fill the price is 100. There a trail of 5
// from 90 (110) has its stop at 90 + 5 = 95 (110 - 5 = 105), so it trades at 100. It names that
// best price itself, or it has it from a trail of 20 that it replaces.
void stop_beyond_the_price(int way, bool replaced) {
    Host host;
    auto follows = reduce(1, "trail");
    follows.trigger = no::Trail{20};
    no::RequestHandle trail;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            apply(h, put(h, tx(-3 * way, "held")));
            if (replaced) trail = put(h, follows);
        } else if (h.calculations == 2) {
            put(h, priced(reduce(1, "limit"), 100));
        }
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label != "limit") return;
        auto tight = reduce(1, "trail");
        tight.trigger = no::Trail{5};
        if (replaced) return replace_trail(h, trail, tight);
        tight.trigger = no::Trail{5, std::nullopt, std::nullopt, price_at(way, -10)};
        put(h, tight);
    };
    fills_are(host, three_ticks("a stop beyond the price"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -10, 4), bar(way, 2, 4, 4, -7, -7)},
              {{"held", 5, 0}, {"limit", 0, 2}, {"trail", 0, 2}});
}

// A roster holds one that was sold (bought) at 105 (95), and a trail of 1 closes it. The limit
// at 100 takes that lot, at 97 (103), and its price is the last one that the trail sees. The
// next lot comes at 99.50 (100.50), short of the stop at 100 + 1 (100 - 1). From there the
// trail goes on: it trades at 99.50 + 1 (100.50 - 1).
void last_lot_of_a_roster(int way) {
    RosterHost host;
    no::CohortHandle roster{};
    no::RequestHandle trail;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            roster = h.cohort_open();
            const auto held = put(h, tx(-way, "held"));
            h.cohort_add(roster, held);
            apply(h, held);
            trail = put(h, roster_close(roster, "trail", no::Trail{1}));
            put(h, priced(reduce(1, "limit"), 100));
        } else if (h.calculations == 2) {
            const auto state = h.trail_state(trail);
            REQUIRE(state && state->activated);
            near(state->best_price, 100);
            h.cohort_add(roster, put(h, tx(-way, "next")));
        }
    };
    fills_are(host, three_ticks("the last lot of a roster"), way,
              {bar(way, 0, 5, 5, 5, 5), bar(way, 1, 5, 5, -7, -7), bar(way, 2, -0.5, 1, -0.5, 1)},
              {{"held", 5, 0}, {"limit", 0}, {"next", -0.5, 2}, {"trail", 0.5, 2}});
}

// Ticks of 0.25. The bar opens between two of them, at 100.30 (99.70), and goes down (up) from
// there. A trail without a distance has its best price there, and "the first price beyond it
// ends the ride, at the best price" (native-engine.md), booked on the tick 100.25 (99.75). A
// stop at 100.30 (99.70), sent in the notice of that fill, has no turn there: the way only goes
// on. It trades at the corner, at 99 (101).
void trail_at_a_raw_opening(int way) {
    Host host;
    host.calculation = [way](Host& h) {
        if (h.calculations != 1) return;
        apply(h, put(h, tx(2 * way, "held")));
        auto rides = reduce(1, "trail");
        rides.trigger = no::Trail{0};
        put(h, rides);
    };
    host.notification = [way](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label != "trail") return;
        auto stop = reduce(1, "stop");
        stop.trigger = no::Stop{price_at(way, 0.30)};
        put(h, stop);
    };
    auto setup = three_ticks("a trail at a raw opening");
    setup.price_tick = 0.25;
    setup.price_grid = NativePriceGrid::QuantizeFills;
    fills_are(host, setup, way, {bar(way, 0, 0, 0, 0, 0), bar(way, 1, 0.30, 0.30, -1, -0.5)},
              {{"held", 0, 0}, {"trail", 0.25}, {"stop", -1}});
}

}  // namespace

int main() {
    test("a long's target at an opening", [] { target_at_an_opening(1, false); });
    test("a short's target at an opening", [] { target_at_an_opening(-1, false); });
    test("a long's target that needs its ticks at an opening", [] { target_at_an_opening(1, true); });
    test("a short's target that needs its ticks at an opening", [] { target_at_an_opening(-1, true); });
    test("a buy at the opening after a short way", [] { opening_after_a_short_way(1); });
    test("a sale at the opening after a short way", [] { opening_after_a_short_way(-1); });
    test("two buys sent at an opening", [] { sent_at_an_opening(1); });
    test("two sales sent at an opening", [] { sent_at_an_opening(-1); });
    test("a long's child at an opening", [] { child_at_an_opening(1, false); });
    test("a short's child at an opening", [] { child_at_an_opening(-1, false); });
    test("a long's child sent at an opening", [] { child_at_an_opening(1, true); });
    test("a short's child sent at an opening", [] { child_at_an_opening(-1, true); });
    test("a buy touched on a smaller bar", [] { touch_on_a_smaller_bar(1, false); });
    test("a sale touched on a smaller bar", [] { touch_on_a_smaller_bar(-1, false); });
    test("a buy that needs its ticks on a smaller bar", [] { touch_on_a_smaller_bar(1, true); });
    test("a sale that needs its ticks on a smaller bar", [] { touch_on_a_smaller_bar(-1, true); });
    test("a buy touched on a made path", [] { touch_on_a_made_path(1, false); });
    test("a sale touched on a made path", [] { touch_on_a_made_path(-1, false); });
    test("a buy that needs its ticks on a made path", [] { touch_on_a_made_path(1, true); });
    test("a sale that needs its ticks on a made path", [] { touch_on_a_made_path(-1, true); });
    test("a buy at a print", [] { print_past_a_limit(1); });
    test("a sale at a print", [] { print_past_a_limit(-1); });
    test("a long's stop behind its limit at a print", [] { stop_behind_a_limit(1); });
    test("a short's stop behind its limit at a print", [] { stop_behind_a_limit(-1); });
    test("a buy in a minute without a print", [] { minute_without_a_print(1); });
    test("a sale in a minute without a print", [] { minute_without_a_print(-1); });
    test("a buy touched after its stop", [] { touch_after_a_stop(1); });
    test("a sale touched after its stop", [] { touch_after_a_stop(-1); });
    for (const int way : {1, -1}) {
        const bool buy = way > 0;
        for (const bool own : {false, true})
            test(buy ? "a buy sent at a corner" : "a sale sent at a corner", [&] { sent_at_a_corner(way, own); });
        for (const bool turns : {false, true}) {
            test(buy ? "a buy's children" : "a sale's children",
                 [&] { children_of_a_limit(way, no::NativeArmFirstMatch::AtArmPrint, turns); });
            test(buy ? "a buy's children behind its price" : "a sale's children behind its price",
                 [&] { children_of_a_limit(way, no::NativeArmFirstMatch::AfterArmPrint, turns); });
        }
        test(buy ? "two buys at one place" : "two sales at one place", [&] { two_limits_at_one_place(way); });
        for (const bool before : {false, true})
            test(buy ? "a stop where two buys have their turn" : "a stop where two sales have their turn",
                 [&] { stop_at_that_place(way, before); });
        test(buy ? "a stop that waited for a buy" : "a stop that waited for a sale",
             [&] { stop_that_waited_for_the_lot(way); });
        test(buy ? "a buy sent again at its fill" : "a sale sent again at its fill",
             [&] { sent_again_at_its_fill(way); });
        test(buy ? "a buy sent at its own place" : "a sale sent at its own place",
             [&] { sent_at_its_own_place(way); });
        for (const bool ends_there : {false, true})
            test(buy ? "a buy sent on a way back" : "a sale sent on a way back",
                 [&] { sent_on_a_way_back(way, ends_there); });
        test(buy ? "a buy's trail on the trigger grid" : "a sale's trail on the trigger grid",
             [&] { trail_on_the_trigger_grid(way); });
        for (const bool replaced : {false, true}) {
            test(buy ? "who stood there before a buy" : "who stood there before a sale",
                 [&] { who_stood_there_before(way, replaced); });
            test(buy ? "a buy on a way from inside its price" : "a sale on a way from inside its price",
                 [&] { way_from_inside_the_limit(way, replaced); });
            test(buy ? "a stop beyond a buy's price" : "a stop beyond a sale's price",
                 [&] { stop_beyond_the_price(way, replaced); });
        }
        test(buy ? "a best price inside a buy's" : "a best price inside a sale's",
             [&] { best_price_inside_the_limit(way); });
        test(buy ? "a target that stood there before a buy" : "a target that stood there before a sale",
             [&] { target_that_stood_there(way); });
        test(buy ? "a buy of a roster's last lot" : "a sale of a roster's last lot",
             [&] { last_lot_of_a_roster(way); });
        test(buy ? "a long's trail at a raw opening" : "a short's trail at a raw opening",
             [&] { trail_at_a_raw_opening(way); });
    }
    test("an overflowing limit distance is refused before consuming the run", [] {
        Host host;
        auto setup = spec("limit distance");
        setup.price_tick = 0x1p1021;
        setup.limit_fill_penetration_ticks = 8;
        const Bar warmup{100, 100, 100, 100, 1, T};
        REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
        REQUIRE(!host.stream_begin(&warmup, 1, "1", "1"));
        const auto failure = run_failure_value_of(host);
        CHECK(failure.code == RunFailureCode::strategy_settings_rejected);
        CHECK(failure.args && *failure.args == R"({"field":"price_grid"})");
        CHECK(host.calculations == 0);

        // A second attempt must still diagnose the distance, not a spent run number.
        REQUIRE(host.native_state().kind == NativeLifecycleKind::Ready);
        REQUIRE(!host.stream_begin(&warmup, 1, "1", "1"));
        const auto again = run_failure_value_of(host);
        CHECK(again.code == failure.code && again.args && failure.args && *again.args == *failure.args);
    });
    return failures == 0 ? 0 : 1;
}
