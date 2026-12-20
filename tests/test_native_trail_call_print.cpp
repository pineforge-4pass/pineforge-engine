// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

struct PrintHost final : Host {
    no::RequestHandle trail;
    double sign = 1;

    void check_arm(double price, int64_t time, std::size_t count) {
        const auto state = trail_state(trail);
        REQUIRE(state && state->activated);
        CHECK(state->best_price == price);
        CHECK(state->current_level == price - sign);
        const auto arms = events<no::ActivatedEvent>(*this);
        REQUIRE(arms.size() == count);
        const auto& arm = arms.back();
        CHECK(arm.definition->handle == trail);
        CHECK(arm.kind == no::ActivationKind::TrailArm);
        CHECK(arm.ordinal == state->activation_ordinal);
        CHECK(arm.cursor.point.ordinal > arm.definition->birth.acceptance_ordinal);
        CHECK(arm.cursor.point.provenance == NativePriceProvenance::ObservedPrint);
        CHECK(arm.cursor.point.effective_time_ms == time);
        CHECK(arm.cursor.point.source_price_time_ms == time);
        CHECK(arm.cursor.t == 0 && arm.reached_price == price);
    }

    void on_native_tick(const Bar& bar, const NativeTickContext&) override {
        if (bar.timestamp != T + 2) return;
        // Only the new print has reached the replacement's start.
        auto next = reduce(1);
        next.trigger = no::Trail{1, bar.close - sign};
        const auto result = replace(trail, next);
        REQUIRE(result.successor);
        trail = *result.successor;
        check_arm(bar.close, T + 2, 2);
    }
};

void open_at(Host& h, double sign, double price) {
    auto setup = spec("trail-call-print");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(h.configure_native(setup).status == NativeSetupStatus::Applied);
    const Bar warmup{100, 100, 100, 100, 1, T - 60000};
    REQUIRE(h.stream_begin(&warmup, 1, "1", "1"));
    REQUIRE(h.stream_push_tick({T, 1, 100, 1}));
    put(h, tx(sign));
    REQUIRE(h.stream_push_tick({T + 1, 2, price, 1}));
    REQUIRE(h.physical_position().signed_units == sign);
}

void arm_on_call(double sign) {
    PrintHost h;
    h.sign = sign;
    const double price = 100 - 3 * sign;
    open_at(h, sign, price);
    auto order = reduce(1);
    order.trigger = no::Trail{1, price - sign};
    h.trail = put(h, order);
    h.check_arm(price, T + 1, 1);

    REQUIRE(h.stream_push_tick({T + 2, 3, 100, 1}));
    CHECK(h.physical_position().signed_units == sign);
    REQUIRE(h.stream_push_tick({T + 3, 4, 100 - sign, 1}));
    REQUIRE(h.stream_end(false));
    const auto activations = events<no::ActivatedEvent>(h);
    REQUIRE(activations.size() == 3);
    CHECK(activations.back().kind == no::ActivationKind::TrailTrigger);
    CHECK(activations.back().cursor.point.effective_time_ms == T + 3);
    CHECK(h.physical_position().signed_units == 0);
}

void sub_tick_start(double sign) {
    Host h;
    open_at(h, sign, 103);
    auto order = reduce(1);
    order.trigger = no::Trail{1, 0.004};
    const auto trail = put(h, order);
    const auto at_call = h.trail_state(trail);
    REQUIRE(at_call);
    CHECK(at_call->activated == (sign > 0));
    CHECK(at_call->best_price == (sign > 0 ? 103 : 0));

    REQUIRE(h.stream_push_tick({T + 2, 3, 104, 1}));
    CHECK(h.physical_position().signed_units == sign);
    CHECK(events<no::ActivatedEvent>(h).size() == (sign > 0 ? 1u : 0u));
    const auto after = h.trail_state(trail);
    REQUIRE(after);
    CHECK(after->activated == (sign > 0));
    CHECK(after->current_level == (sign > 0 ? 103 : 0));
    REQUIRE(h.stream_end(false));
}
} // namespace

int main() {
    r4_test::test("long trail at its call", [] { arm_on_call(1); });
    r4_test::test("short trail at its call", [] { arm_on_call(-1); });
    r4_test::test("short waits for a sub-tick start", [] { sub_tick_start(-1); });
    r4_test::test("long already past a sub-tick start", [] { sub_tick_start(1); });
    return r4_test::failures ? 1 : 0;
}
