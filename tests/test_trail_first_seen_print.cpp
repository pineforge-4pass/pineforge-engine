// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

#include <iostream>
#include <optional>

namespace {
using namespace r4_test;

struct GapHost final : Host {
    no::RequestHandle trail;
    std::optional<NativeTrailState> before_gap;

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        // The opening callback precedes matching. Read the book before the
        // journal gets a chance to process the first print of the new bar.
        if (calculations == 1) before_gap = trail_state(trail);
    }
};

void gap(NativeCloseExecution mode) {
    GapHost host;
    auto setup = spec("first-seen-print");
    setup.price_tick = 1;
    setup.close_execution = mode;
    no::RequestHandle opening;
    host.beginning = [&](Host& h) { opening = put(h, tx(1)); };
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        REQUIRE(h.physical_position().signed_units == 1);
        auto exit = reduce(1);
        exit.owner = no::BindOpening{opening, h.cycle()};
        exit.trigger = no::Trail{5, std::nullopt};
        host.trail = put(h, exit);
    };
    // Flat bars keep the best at the first print the trail sees.
    run(host, setup, {100, 90});
    completed(host);
    const auto activations = events<no::ActivatedEvent>(host);
    if (!host.before_gap || activations.empty()) {
        std::cerr << "NOT COMPARED " << scenario << ": opening observation "
                  << host.before_gap.has_value() << "/1, activations "
                  << activations.size() << " (expected at least 1)\n";
        ++failures;
        return;
    }
    const auto& arm = activations.front();
    REQUIRE(arm.kind == no::ActivationKind::TrailArm && arm.definition && arm.definition->handle == host.trail);
    // expectation corrected: "after close" started at 100 and sold at 90 -> starts
    // at 90 and is held, because a trail counts from the first price after its
    // call. The round behind the calculation still has the price of that call.
    CHECK(!host.before_gap->activated);
    CHECK(arm.cursor.point.path_phase == NativePathPhase::Open && arm.reached_price == 90);
    CHECK(host.rows().empty() && host.physical_position().signed_units == 1);
    const auto state = host.trail_state(host.trail);
    REQUIRE(state && state->activated);
    CHECK(state->best_price == 90 && state->current_level == 85);
    // expectation corrected: 90 -> 100, because the position's best price counts from its
    // fill at 100 (docs/pages/live-surface.md: high since the fill) and not from the trail's start.
    CHECK(host.trail_best_price() == 100);
}
} // namespace

int main() {
    test("next open", [] { gap(NativeCloseExecution::NextEligiblePoint); });
    test("after close", [] { gap(NativeCloseExecution::AfterCalculation); });
    return failures ? 1 : 0;
}
