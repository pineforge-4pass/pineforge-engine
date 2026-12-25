// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

#include <optional>
#include <vector>

namespace {
using namespace r4_test;

struct PrintHost final : Host {
    no::RequestHandle trail;
    double sign = 1;

    // The price of its call counts for nothing, so no trail has started there.
    void check_waiting() {
        const auto state = trail_state(trail);
        REQUIRE(state);
        CHECK(!state->activated && events<no::ActivatedEvent>(*this).empty());
    }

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
        // expectation corrected: started at T+2 -> waiting, because an order
        // sent before a print is matched has its first turn at the next one.
        check_waiting();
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
    // expectation corrected: started at T+1 -> waiting, because a trail counts
    // from the first price after its call.
    h.check_waiting();

    REQUIRE(h.stream_push_tick({T + 2, 3, 100, 1}));
    CHECK(h.physical_position().signed_units == sign);
    // expectation corrected: best 100 -> 99.5 long and 100.5 short, because the
    // replacement was sent at 100 and this is the first price after that call.
    REQUIRE(h.stream_push_tick({T + 3, 4, 100 - .5 * sign, 1}));
    h.check_arm(100 - .5 * sign, T + 3, 1);
    CHECK(h.physical_position().signed_units == sign);
    // One point behind that best price.
    REQUIRE(h.stream_push_tick({T + 4, 5, 100 - 1.5 * sign, 1}));
    REQUIRE(h.stream_end(false));
    const auto activations = events<no::ActivatedEvent>(h);
    // expectation corrected: 3 -> 2, because the replaced trail had no turn and
    // so no start of its own.
    REQUIRE(activations.size() == 2);
    CHECK(activations.back().kind == no::ActivationKind::TrailTrigger);
    CHECK(activations.back().cursor.point.effective_time_ms == T + 4);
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
    // expectation corrected: a long trail started at its call -> neither has,
    // because a trail counts from the first price after its call.
    CHECK(!at_call->activated && at_call->best_price == 0);

    REQUIRE(h.stream_push_tick({T + 2, 3, 104, 1}));
    CHECK(h.physical_position().signed_units == sign);
    CHECK(events<no::ActivatedEvent>(h).size() == (sign > 0 ? 1u : 0u));
    const auto after = h.trail_state(trail);
    REQUIRE(after);
    CHECK(after->activated == (sign > 0));
    CHECK(after->current_level == (sign > 0 ? 103 : 0));
    REQUIRE(h.stream_end(false));
}

// Two trails close one of two units each. The first runs since the print at 103.
// The print at 105 is the start of the second, and the order sent behind it
// trades there too. "A trail counts from the first price after its call, for its
// start and for its best price" (docs/pages/native-engine.md), so 105 is the best
// price of both. The first stop, one point behind, sells at 104.
void start_beside_a_running_trail(double sign) {
    Host h;
    open_at(h, 2 * sign, 100);
    auto order = reduce(1);
    order.trigger = no::Trail{1, 100 + 2 * sign};
    const auto running = put(h, order);
    REQUIRE(h.stream_push_tick({T + 2, 3, 100 + 3 * sign, 1}));
    order.trigger = no::Trail{3, 100 + 5 * sign};
    const auto starting = put(h, order);
    put(h, tx(sign));
    REQUIRE(h.stream_push_tick({T + 3, 4, 100 + 5 * sign, 1}));
    CHECK(h.physical_position().signed_units == 3 * sign);
    for (const auto& trail : {running, starting}) {
        const auto state = h.trail_state(trail);
        REQUIRE(state && state->activated);
        CHECK(state->best_price == 100 + 5 * sign);
    }
    REQUIRE(h.stream_push_tick({T + 4, 5, 100 + 4 * sign, 1}));
    CHECK(h.physical_position().signed_units == 2 * sign);
    REQUIRE(h.stream_end(false));
}

// One is held from 100. A bar closes at 104 (96), and its calculation sends a trail with its
// start at 103 (97) and a distance of 2. The next bar goes from 103 (97) to 102 (98). "A trail
// counts from the first price after its call" (docs/pages/native-engine.md): it starts at 103
// (97), and its stop at 101 (99) isn't met. With `order_rules.trail_counts_call` "a trail counts
// the price at which it is sent, for its start and for its best price" (native_run_spec.hpp): it
// runs at once, its best price is 104 (96), and its stop at 102 (98) trades. A close of
// everything meets its lots with that start.
void sent_past_its_start(double sign, bool counts, bool everything) {
    Host h;
    no::RequestHandle trail;
    std::optional<NativeTrailState> at_call, behind;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) {
            apply(host, put(host, tx(sign)));
        } else if (host.calculations == 2) {
            auto order = everything ? flat() : reduce(1);
            order.trigger = no::Trail{2, 100 + 3 * sign};
            trail = put(host, order);
            at_call = host.trail_state(trail);
        } else {
            behind = host.trail_state(trail);
        }
    };
    auto setup = spec("trail-sent-past-its-start");
    setup.price_tick = 1;
    setup.order_rules.trail_counts_call = counts;
    REQUIRE(h.configure_native(setup).status == NativeSetupStatus::Applied);
    const auto bar = [&](int minute, double from, double to) {
        const double open = 100 + from * sign, close = 100 + to * sign;
        return Bar{open, std::max(open, close), std::min(open, close), close, 1,
                   T + int64_t(minute) * 60000};
    };
    const std::vector<Bar> bars{bar(0, 0, 0), bar(1, 0, 4), bar(2, 3, 2)};
    h.run(bars.data(), int(bars.size()));
    completed(h);

    REQUIRE(at_call);
    CHECK(at_call->activated == counts);
    const auto activations = events<no::ActivatedEvent>(h);
    REQUIRE(activations.size() == (counts ? 2u : 1u)); // its start, and its stop once that is met
    CHECK(activations[0].kind == no::ActivationKind::TrailArm);
    CHECK(activations[0].reached_price == 100 + (counts ? 4 : 3) * sign);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == (counts ? 2u : 1u));
    if (counts) {
        CHECK(at_call->best_price == 100 + 4 * sign && at_call->current_level == 100 + 2 * sign);
        CHECK(fills[1].interval_index() == 2 && fills[1].resolved_price == 100 + 2 * sign);
    } else {
        REQUIRE(behind && behind->activated);
        CHECK(behind->best_price == 100 + 3 * sign && behind->current_level == 100 + sign);
    }
    CHECK(h.physical_position().signed_units == (counts ? 0 : sign));
}

// Every fill slips by one. A bar opens at 104 (96), where one is bought (sold) at 105 (95). In the
// notice of that fill the program sends a trail with its start at 103 (97) and a distance of 2. It
// stands at "the price at which the order trades, before its slippage" (native-engine.md), so with
// `order_rules.trail_counts_call` the best price is 104 (96) and the stop at 102 (98). The bar goes
// there, and the close books 101 (99). From 105 (95) the stop would be at 103 (97).
void sent_in_the_notice_of_a_fill(double sign) {
    Host h;
    std::optional<NativeTrailState> at_call;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(sign));
    };
    h.notification = [&](Host& host, const no::ExecutionAppliedEvent&) {
        if (host.notified.size() != 1) return;
        auto order = reduce(1);
        order.trigger = no::Trail{2, 100 + 3 * sign};
        at_call = host.trail_state(put(host, order));
    };
    auto setup = spec("trail-sent-in-a-notice");
    setup.price_tick = 1;
    setup.slippage_ticks = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.order_rules.trail_counts_call = true;
    REQUIRE(h.configure_native(setup).status == NativeSetupStatus::Applied);
    const double open = 100 + 4 * sign, close = 100 + 2 * sign;
    const std::vector<Bar> bars{{100, 100, 100, 100, 1, T},
                                {open, std::max(open, close), std::min(open, close), close, 1, T + 60000}};
    h.run(bars.data(), int(bars.size()));
    completed(h);

    REQUIRE(at_call && at_call->activated);
    CHECK(at_call->best_price == open && at_call->current_level == close);
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].resolved_price == 100 + 5 * sign);
    CHECK(fills[1].interval_index() == 1 && fills[1].resolved_price == 100 + sign);
    CHECK(h.physical_position().signed_units == 0);
}
} // namespace

int main() {
    r4_test::test("long trail at its call", [] { arm_on_call(1); });
    r4_test::test("short trail at its call", [] { arm_on_call(-1); });
    r4_test::test("short waits for a sub-tick start", [] { sub_tick_start(-1); });
    r4_test::test("long already past a sub-tick start", [] { sub_tick_start(1); });
    r4_test::test("long trail runs where another starts", [] { start_beside_a_running_trail(1); });
    r4_test::test("short trail runs where another starts", [] { start_beside_a_running_trail(-1); });
    for (const double sign : {1.0, -1.0})
        r4_test::test("a trail sent in the notice of a fill", [&] { sent_in_the_notice_of_a_fill(sign); });
    for (const double sign : {1.0, -1.0})
        for (const bool counts : {false, true})
            for (const bool everything : {false, true})
                r4_test::test(counts ? "a trail that counts the price of its call"
                                     : "a trail sent past its start",
                              [&] { sent_past_its_start(sign, counts, everything); });
    return r4_test::failures ? 1 : 0;
}
