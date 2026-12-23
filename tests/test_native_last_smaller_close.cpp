// SPDX-License-Identifier: Apache-2.0
// The close of the last smaller bar is a price like the others, wherever the chart closes:
// "Behind the last order take the account look. A margin call trades here at once and has its own
// hooks. Then offer on_native_print_end." "With EachPoint, one Tick recalculation after the
// point's matching is finished" (docs/pages/native-engine.md, "Chronology contract", 4 and 6).
// on_native_sub_bar "fires once after each retained lower-timeframe sub-bar's whole matching
// path", and "the account still looks at the chart's close, behind its look where the last sub-bar
// ends" (the same page, "Sub-bars"). Version 1.16.0 looked at the last smaller close as well.
//
// Red before the change: the account looked there only when the chart closed there too, and then
// behind the calculation and behind the hook of the smaller bar. The print of a fill there ended
// behind them as well. With a chart close elsewhere there was no sale at 99, and none at all if
// the money was enough at the chart's close.
//
// Every row runs from a long and as its mirror image, along the way between the corners and with
// an order's price only at the corners.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

// Prices are offsets from 100, and units count on the side of the position.
struct Program : Host {
    explicit Program(double way) : side(way) {}
    double side;
    std::string heard; // since the first fill, with the units held each time
    std::vector<no::MarginCallEvent> calls;
    std::function<void()> at_call;

    double at(double offset) const { return 100 + side * offset; }
    no::RequestHandle send(double units, const char* label, no::Trigger trigger) {
        auto request = tx(side * units, label);
        request.trigger = trigger;
        return put(*this, request);
    }
    void hear(const char* what) {
        if (notified.empty()) return;
        const int held = int(side * physical_position().signed_units);
        heard += std::string(what) + ' ' + std::to_string(held) + "; ";
    }
    void on_native_print_end(const NativeDecisionContext&) override { hear("print"); }
    void on_native_sub_bar(const Bar&, const NativeDecisionContext&) override { hear("smaller"); }
    void on_native_margin_call(const no::MarginCallEvent& call) override {
        calls.push_back(call);
        hear("sale");
        if (at_call) at_call();
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason, const no::ExecutionAppliedEvent*) override {
        if (reason != NativeCalculationReason::BarClose) return hear("point");
        hear("close");
        on_native_bar(bar, context);
    }
};

// Bar 1 stands still. The last smaller bar of bar 2 goes from -2 to -3, up to 1 and back to -1,
// and the chart closes at `close`. The account has 1012 and needs half of what is held. A call
// sells five times what is missing, in whole units.
void play(Program& program, bool corners, double close) {
    auto setup = spec("last-smaller-close");
    setup.input_tf = setup.script_tf = "2";
    setup.initial_capital = 1012;
    setup.quantity_grid = 1;
    setup.calculation = NativeCalculationTrigger::EachPoint;
    setup.exact_waypoint_execution = corners;
    setup.margin = NativeMarginModel{.5, .5, .5, .5, 5};
    const auto bar = [&](int minute, double open, double most, double least, double last) {
        const double one = program.at(most), other = program.at(least);
        return Bar{program.at(open), std::max(one, other), std::min(one, other), program.at(last),
                   1, T + int64_t(minute) * 60000};
    };
    IntrabarPath::lower_tf smaller;
    smaller.tf = "1";
    smaller.bars = {bar(0, -2, -2, -2, -2), bar(1, -2, -2, -2, -2), bar(2, -2, -2, -2, -2),
                    bar(3, -2, 1, -3, -1)};
    setup.intrabar.value = smaller;
    REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar chart[]{bar(0, -2, -2, -2, -2), bar(2, -2, 1, std::min(-3., close), close)};
    program.run(chart, 2);
    completed(program);
}

template<class Row> void each_way(Row row) {
    for (const double side : {1., -1.}) for (const bool corners : {false, true})
        for (const double close : {-1., 1., -8.}) row(side, corners, close);
}

// Twenty are opened at 1, where the way of the last smaller bar turns.
//   long, at 101:  1012 cover 20 * 101 / 2 = 1010
//     at 99:  972 against 990.  5 * 18 / 49.5 = 1.8, so 1 is sold and 19 stay
//     at 92:  1010 - 19 * 9 = 839 against 19 * 46 = 874.  5 * 35 / 46 = 3.8, so 16 stay
//   short, at 99:  1012 cover 990
//     at 101: 972 against 1010. 5 * 38 / 50.5 = 3.8, so 3 are bought back and 17 stay
//     at 108: 1006 - 17 * 9 = 853 against 17 * 54 = 918. 5 * 65 / 54 = 6.02, so 11 stay
// At the chart's close of 1 the money is enough, also for all twenty.
// A trail that opens one more unit is sent behind that fill. It has seen the last smaller close,
// and the chart's own close doesn't move it: its best price is -1, its stop is at -1 + 3 = 2.
void account_sells_at_the_last_smaller_close() {
    each_way([](double side, bool corners, double close) {
        for (const bool trails : {false, true}) {
            Program program(side);
            no::RequestHandle trail;
            const auto trail_stands = [&] {
                if (!trails) return;
                const auto state = program.trail_state(trail);
                REQUIRE(state && state->activated);
                near(state->best_price, program.at(-1));
                near(state->current_level, program.at(2));
            };
            program.calculation = [&](Host&) {
                if (program.calculations == 1) program.send(20, "entry", no::Stop{program.at(1)});
                else trail_stands();
            };
            program.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
                if (trails && fill.request().label == "entry") trail = program.send(1, "trail", no::Trail{3});
            };
            program.at_call = trail_stands;
            play(program, corners, close);

            const bool again = close == -8;
            const std::string first = side > 0 ? "19; " : "17; ", second = side > 0 ? "16; " : "11; ";
            std::string expected = "print 20; point 20; sale " + first + "print " + first
                + "point " + first + "smaller " + first;
            if (again) expected += "sale " + second + "print " + second;
            expected += "close " + (again ? second : first);
            if (program.heard != expected)
                std::printf(" chart close %g: %s\n expected: %s\n", program.at(close),
                            program.heard.c_str(), expected.c_str());
            CHECK(program.heard == expected);
            REQUIRE(program.calls.size() == (again ? 2u : 1u));
            near(program.calls[0].fill_price, program.at(-1));
            CHECK(program.calls[0].id == "Margin call 0");
            if (!again) continue;
            near(program.calls[1].fill_price, program.at(-8));
            CHECK(program.calls[1].id == "Margin call 1");
        }
    });
}

// One unit, bought exactly where the last smaller bar ends. The money is enough everywhere.
void fill_there_ends_its_print_first() {
    each_way([](double side, bool corners, double close) {
        Program program(side);
        program.calculation = [&](Host&) {
            if (program.calculations == 1)
                program.send(1, "entry", no::StopLimit{program.at(1), program.at(-1)});
        };
        play(program, corners, close);
        CHECK(program.calls.empty());
        const auto fills = events<no::ExecutionAppliedEvent>(program);
        REQUIRE(fills.size() == 1);
        near(fills[0].resolved_price, program.at(-1));
        if (program.heard != "print 1; point 1; smaller 1; close 1; ")
            std::printf(" chart close %g: %s\n", program.at(close), program.heard.c_str());
        CHECK(program.heard == "print 1; point 1; smaller 1; close 1; ");
    });
}

} // namespace

int main() {
    test("the account sells at the last smaller close", account_sells_at_the_last_smaller_close);
    test("a fill there ends its print first", fill_there_ends_its_print_first);
    std::printf("test_native_last_smaller_close: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
