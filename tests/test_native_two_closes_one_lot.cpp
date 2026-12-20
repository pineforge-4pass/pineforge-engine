// Two closes that one visit of the order machine trades against one lot are
// both delivered, and the run completes.
//
// Target: NativeOrderLink::collect and NativeOrderLink::delivery
// (src/native_order_link.cpp). The machine trades a whole visit before the
// link delivers the first of its fills (order_machine::Machine::jump,
// move_to, this_point), and each fill cuts the lots on the machine's live
// state (Machine::spend), so the first close of a visit can take part of a
// lot and the second close the rest. Each delivery names the opening of every
// lot its fill cut, so that opening must still be known when the second
// close is delivered.
//
// Red before the fix: the first delivery forgot the lot, because the
// machine's state at the end of the visit no longer held it; the second
// delivery's lookup threw std::out_of_range, the run failed at that visit
// (lifecycle Failed, error "map::at") and neither close was applied.
//
// Source-free: it drives the native host only.
#include "native_current_fixture.hpp"

#include <cstddef>
#include <cstdio>

using namespace r4_test;

namespace {

// One long lot of two units. One calculation sends two market closes of one
// unit each, so the next visit that trades market orders trades both against
// that lot: the visit after the calculation, or the next bar's open.
void two_closes_one_lot(NativeCloseExecution close) {
    Host h;
    h.calculation = [](Host& host) {
        switch (host.calculations - 1) {
        case 0: put(host, tx(2, "lot")); break;
        case 1:
            REQUIRE(host.lots().size() == 1);
            put(host, reduce(1, "first"));
            put(host, reduce(1, "second"));
            break;
        default: break;
        }
    };
    auto setup = spec("two-closes-one-lot");
    setup.close_execution = close;
    run(h, setup, {100, 100, 100, 100});
    if (!h.last_error().empty()) std::printf("  %s: error '%s'\n", scenario, h.last_error().c_str());
    CHECK(h.last_error().empty());
    CHECK(h.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(h.calculations == 4);

    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].request().label == "lot" && fills[0].opened_units == 2 && fills[0].closed_units == 0);
    for (std::size_t index = 1; index < fills.size(); ++index) {
        const auto& label = fills[index].request().label;
        CHECK(label == "first" || label == "second");
        CHECK(fills[index].closed_units == 1 && fills[index].opened_units == 0);
        // Both closes trade at the same bar.
        CHECK(fills[index].interval_index() == fills[1].interval_index());
    }
    CHECK(fills[1].request().label != fills[2].request().label);
    CHECK(h.lots().empty());
    near(h.physical_position().signed_units, 0.0);
}

}  // namespace

int main() {
    test("two closes after the calculation", [] {
        two_closes_one_lot(NativeCloseExecution::AfterCalculation);
    });
    test("two closes at the next open", [] {
        two_closes_one_lot(NativeCloseExecution::NextEligiblePoint);
    });
    std::printf("test_native_two_closes_one_lot: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
