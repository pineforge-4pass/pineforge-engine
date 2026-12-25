// SPDX-License-Identifier: Apache-2.0
// "An ordinary execution notification anchors at its resolved execution price."
// (docs/pages/native-engine.md.) The calculation behind the fill stands there
// too. Both do so inside a way of the bar and where the way ends, with the
// slippage of the fill, and what a program sends there at once trades from that
// price, as in version 1.16.0. Every row runs long and as its mirror image.
#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {

struct Program : Host {
    using Fill = no::ExecutionAppliedEvent;
    Program(double way, bool behind) : side(way), calculates(behind) {}
    double side;
    bool calculates; // answers from the calculation behind the fill, not from its notice
    int answers = 0;
    std::function<void(const Fill&, const NativeDecisionContext&)> answer;

    double at(double offset) const { return 100 + side * offset; }
    void hear(const Fill& fill, const NativeDecisionContext& context) {
        if (fill.request().label != "entry") return;
        ++answers;
        answer(fill, context);
    }
    void on_native_applied(const Fill& fill, const NativeDecisionContext& context) override {
        Host::on_native_applied(fill, context);
        if (!calculates) hear(fill, context);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason, const Fill* cause) override {
        if (reason == NativeCalculationReason::BarClose) on_native_bar(bar, context);
        else if (calculates) hear(*cause, context);
    }
};

// Bars 1 and 3 stand still. Bar 2 goes from 0 to -7, up to 8.5 and back to 0. A
// stop bought at `level` waits for it from bar 1.
void play(Program& program, double level, int slippage) {
    program.calculation = [&](Host&) {
        if (program.calculations != 1) return;
        auto entry = tx(program.side, "entry");
        entry.trigger = no::Stop{program.at(level)};
        put(program, entry);
    };
    auto setup = spec("notice-at-the-fill");
    setup.price_tick = .25;
    setup.slippage_ticks = slippage;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    if (program.calculates) setup.calculation = NativeCalculationTrigger::BarCloseAndFills;
    REQUIRE(program.configure_native(setup).status == NativeSetupStatus::Applied);
    const double one = program.at(8.5), other = program.at(-7);
    const Bar bars[]{{100, 100, 100, 100, 1, T},
                     {100, std::max(one, other), std::min(one, other), 100, 40, T + 60000},
                     {100, 100, 100, 100, 1, T + 120000}};
    program.run(bars, 3);
    completed(program);
    CHECK(program.answers == 1);
}

template<class Test> void both_sides_and_hooks(Test test) {
    for (const double side : {1., -1.})
        for (const bool behind : {false, true}) {
            Program program(side, behind);
            test(program);
        }
}

// A close sent at once starts from the price of the fill and pays the slippage
// once more: bought at 8.5 + 0.25, sold at 8.75 - 0.25.
void point_and_order_at_once() {
    struct Row { double level; int slippage; };
    for (const Row& row : {Row{2, 0}, Row{2, 1}, Row{8.5, 0}, Row{8.5, 1}})
        both_sides_and_hooks([&](Program& program) {
            const double price = program.at(row.level + .25 * row.slippage);
            program.answer = [&](const Program::Fill& fill, const NativeDecisionContext& context) {
                near(fill.resolved_price, price);
                const auto point = program.current_execution_point();
                REQUIRE(point);
                near(point->price, price);
                CHECK(point->quote_kind == NativeCurrentQuoteKind::ExecutionAnchor);
                for (const auto& at : {context.coordinate, point->decision.coordinate}) {
                    CHECK(at.effective_time_ms == T + 60000);
                    CHECK(at.interval_index == 1);
                    CHECK(at.path_phase == (program.side > 0 ? NativePathPhase::High : NativePathPhase::Low));
                }
                const auto out = apply(program, put(program, flat("out")));
                near(out.raw_price, price);
                near(out.resolved_price, program.at(row.level));
            };
            play(program, row.level, row.slippage);
            CHECK(program.physical_position().signed_units == 0);
        });
}

// "Resolved uses the match price for AtMatch and the call price for
// AtAcceptance." (native_order.hpp, SizePrice.) The money of ten units at the
// fill buys ten units there; at either end of the way it would buy others.
void size_at_the_call() {
    both_sides_and_hooks([](Program& program) {
        program.answer = [&](const Program::Fill& fill, const NativeDecisionContext&) {
            no::Sized size;
            size.side = program.side > 0 ? no::Side::Long : no::Side::Short;
            size.basis = no::CashValue{10 * fill.resolved_price};
            size.time = no::SizeTime::AtAcceptance;
            const auto more = apply(program, put(program, {size, "more", ""}));
            near(more.opened_units, 10 * program.side);
        };
        play(program, 2, 0);
    });
}

}  // namespace

int main() {
    test("the point and an order at once", point_and_order_at_once);
    test("a size worked out at the call", size_at_the_call);
    std::printf("native notice at the fill: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
