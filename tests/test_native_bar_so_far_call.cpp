// SPDX-License-Identifier: Apache-2.0
// "A fill inside a segment (a trigger crossed between two path points) comes
// before the walk reaches the segment's destination: on_native_applied and
// OrderFill read a bar that still ends at the segment's origin, without the
// fill price. It never runs ahead of the cursor." (native_host.hpp,
// current_partial_bar.) The last trades of a way read that bar too: the
// account's own order, and an order from the hook at the end of a print.
#include "native_current_fixture.hpp"

#include <array>
#include <vector>

using namespace r4_test;

namespace {

// Offsets from 100 on the side of the run: open, best, worst, close, volume.
using Prices = std::array<double, 5>;

struct Program : Host {
    explicit Program(double way) : side(way) {
        calculation = [this](Host&) { if (calculations == 1) start(); };
    }
    double side;
    std::function<void()> start;     // in the closing calculation of bar 1
    std::function<void()> print_end; // at the end of the first print that filled an order
    int prints = 0;
    std::vector<Prices> called, heard, calculated; // the margin hook, the notice, the calculation

    double at(double offset) const { return 100 + side * offset; }
    double off(double price) const { return std::round(side * (price - 100) * 1e6) / 1e6; }
    Prices read() const {
        const auto bar = current_partial_bar();
        REQUIRE(bar);
        const double one = off(bar->high), other = off(bar->low);
        return {off(bar->open), std::max(one, other), std::min(one, other), off(bar->close),
                bar->volume};
    }
    static bool last_of_a_way(const no::ExecutionAppliedEvent& fill) {
        return fill.definition->origin == no::RequestOrigin::KernelLiquidation
            || fill.request().label == "reply";
    }
    void on_native_margin_call(const no::MarginCallEvent&) override { called.push_back(read()); }
    void on_native_applied(const no::ExecutionAppliedEvent& fill,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(fill, context);
        if (last_of_a_way(fill)) heard.push_back(read());
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        if (reason != NativeCalculationReason::OrderFill)
            Host::on_native_recalculate(bar, context, reason, cause);
        else if (last_of_a_way(*cause)) calculated.push_back(read());
    }
    void on_native_print_end(const NativeDecisionContext&) override {
        if (print_end && prints++ == 0) print_end();
    }
};

// Bars 1 and 3 stand still. Bar 2 goes from 0 to -7, up to 8.5 and back to 0.
void play(Program& program, NativeRunSpec setup) {
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.calculation = NativeCalculationTrigger::BarCloseAndFills;
    REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
    const double one = program.at(8.5), other = program.at(-7);
    const Bar bars[]{{100, 100, 100, 100, 1, T},
                     {100, std::max(one, other), std::min(one, other), 100, 40, T + 60000},
                     {100, 100, 100, 100, 1, T + 120000}};
    program.run(bars, 3);
    completed(program);
}

void check(const char* where, const std::vector<Prices>& bars, const Prices& wanted) {
    CHECK(!bars.empty());
    for (const auto& bar : bars) {
        CHECK(bar == wanted);
        if (bar != wanted)
            std::printf(" %s: open %g, best %g, worst %g, close %g, volume %g\n", where, bar[0],
                        bar[1], bar[2], bar[3], bar[4]);
    }
}

// The account can't carry 190 units over the first or over the second way.
// Its notices read the bar as version 1.16.0 gave it: up to where that way began.
void margin_call() {
    struct Row { double units; Prices bar; };
    for (const double side : {1., -1.})
        for (const Row& row : {Row{190, {0, 0, 0, 0, 0}}, Row{-190, {0, 0, -7, -7, 0}}}) {
            Program program(side);
            program.start = [&] { put(program, tx(side * row.units, "entry")); };
            auto setup = spec("margin-call-bar");
            setup.margin = NativeMarginModel{.5, .5, .5, .5, 1};
            play(program, setup);
            check("margin hook", program.called, row.bar);
            check("notice", program.heard, row.bar);
            check("calculation", program.calculated, row.bar);
        }
}

// The limit fills at the corner itself. The hook's order trades at that same
// price, so it reads the same bar as the fill before it.
void reply_at_a_corner() {
    for (const double side : {1., -1.}) {
        Program program(side);
        program.start = [&] {
            auto corner = tx(-side, "corner");
            corner.trigger = no::Limit{program.at(8.5)};
            put(program, corner);
        };
        program.print_end = [&] { apply(program, put(program, tx(side, "reply"))); };
        play(program, spec("print-end-bar"));
        check("notice", program.heard, {0, 0, -7, -7, 0});
        check("calculation", program.calculated, {0, 0, -7, -7, 0});
    }
}

}  // namespace

int main() {
    test("the bar so far at a margin call", margin_call);
    test("the bar so far at a reply from the end of a print", reply_at_a_corner);
    std::printf("native bar so far at the last trades of a way: %d checks, %d failures\n", checks,
                failures);
    return failures != 0;
}
