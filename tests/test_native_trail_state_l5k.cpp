// A35 pure-native witness for read-only trail-state observation.
// No generated source host or adapter participates.
#include <pineforge/pineforge.h>
#include "native_current_fixture.hpp"
#include <pineforge/order_machine.hpp>

#include <array>
#include <optional>
#include <type_traits>
#include <vector>

using namespace r4_test;

static_assert(std::is_trivially_copyable_v<NativeTrailState>);

namespace {

class TrailStateHost final : public Host {
public:
    no::RequestHandle trail;
    std::optional<NativeTrailState> at_open;
    std::optional<NativeTrailState> after_retrace;
    std::uint64_t open_hash_before = 0;
    std::uint64_t open_hash_after = 0;
    std::uint64_t retrace_hash_before = 0;
    std::uint64_t retrace_hash_after = 0;

    void on_native_bar_open(const Bar&, const NativeDecisionContext&) override {
        open_hash_before = native_continuation_hash();
        at_open = trail_state(trail);
        open_hash_after = native_continuation_hash();
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        retrace_hash_before = native_continuation_hash();
        after_retrace = trail_state(trail);
        retrace_hash_after = native_continuation_hash();
        Host::on_native_bar(bar, context);
    }
};

void observes_activation_best_level_and_ordinal() {
    TrailStateHost host;
    host.beginning = [&](Host& base) {
        const auto opening = put(base, tx(1.0, "trail-opening"));
        no::Request trail{no::Reduce{no::OwnerOpenedUnits{}}, "observed-trail", ""};
        trail.owner = no::WaitForApplied{opening};
        trail.trigger = no::Trail{20.0, 102.0};
        host.trail = put(base, trail);
    };

    REQUIRE(host.configure_native(spec("l5k-trail-state")).status
            == NativeSetupStatus::Applied);
    // Low-first path: the trail arms at 102, improves through 110, and then
    // retraces to 105 without touching its current level 90.
    const Bar bar{100.0, 110.0, 99.0, 105.0, 1.0, T};
    host.run(&bar, 1);

    REQUIRE(host.at_open.has_value());
    CHECK(!host.at_open->activated);
    CHECK(host.at_open->best_price == 0.0);
    CHECK(host.at_open->current_level == 0.0);
    CHECK(host.at_open->activation_ordinal == 0);
    CHECK(host.open_hash_before == host.open_hash_after);

    REQUIRE(host.after_retrace.has_value());
    CHECK(host.after_retrace->activated);
    near(host.after_retrace->best_price, 110.0);
    near(host.after_retrace->current_level, 90.0);
    CHECK(host.after_retrace->activation_ordinal != 0);
    CHECK(host.retrace_hash_before == host.retrace_hash_after);

    const auto activations = events<no::ActivatedEvent>(host);
    const auto arm = std::find_if(activations.begin(), activations.end(),
        [&](const no::ActivatedEvent& event) {
            return event.definition && event.definition->handle == host.trail
                && event.kind == no::ActivationKind::TrailArm;
        });
    REQUIRE(arm != activations.end());
    CHECK(host.after_retrace->activation_ordinal == arm->ordinal);
    CHECK(arm->cursor.point.path_phase == NativePathPhase::High);
    CHECK(host.physical_position().signed_units == 1.0);
    completed(host);

    CHECK(strategy_position_avg_price(&host) == 100.0);
    CHECK(strategy_trail_best_price(&host) == 110.0);
    CHECK(host.trail_best_price() == 110.0);

    Host plain;
    plain.beginning = [](Host& h) { put(h, tx(1.0)); };
    REQUIRE(plain.configure_native(spec("unprotected")).status == NativeSetupStatus::Applied);
    plain.run(&bar, 1);
    completed(plain);
    REQUIRE(plain.physical_position().signed_units == 1.0);
    CHECK(strategy_position_avg_price(&plain) == 100.0);
    // expectation corrected: nan -> 110, because the best price is the position's and needs
    // no trail. docs/pages/live-surface.md: the high since the fill for a long.
    CHECK(strategy_trail_best_price(&plain) == 110.0);
    CHECK(plain.trail_best_price() == 110.0);
}

void grouped_opening_trails() {
    Host host;
    no::RequestHandle early, late;
    host.beginning = [&](Host& h) {
        const auto opening = put(h, tx(2));
        auto child = reduce(1, "early");
        child.owner = no::WaitForApplied{opening};
        child.group = no::Member{7, 1, no::GroupEffect::Cancel};
        child.trigger = no::Trail{3, 102};
        early = put(h, child);
        child.label = "late";
        child.group = no::Member{7, 2, no::GroupEffect::Cancel};
        child.trigger = no::Trail{7, 108, {}, 112};
        late = put(h, child);
    };
    std::vector<std::optional<NativeTrailState>> a, b;
    host.calculation = [&](Host& h) {
        a.push_back(h.trail_state(early));
        b.push_back(h.trail_state(late));
    };
    auto setup = spec("grouped opening trails");
    setup.price_tick = 1;
    run(host, setup, {100, 104, 110, 109, 107});
    completed(host);
    REQUIRE(a.size() == 5 && b.size() == 5);
    // Rule 12b: 100 is below both starts. A seed cannot start a trail.
    CHECK(a[0] && !a[0]->activated && a[0]->current_level == 0);
    CHECK(b[0] && !b[0]->activated && b[0]->current_level == 0);
    // 104 reaches only 102: the first stop is 104 - 3 = 101.
    CHECK(a[1] && a[1]->activated && a[1]->best_price == 104 && a[1]->current_level == 101);
    CHECK(b[1] && !b[1]->activated && b[1]->current_level == 0);
    // 110 reaches 108: 110 - 3 = 107 and max(110, seed 112) - 7 = 105.
    // The retreat to 109 improves neither best and hits neither stop.
    for (int i : {2, 3}) {
        CHECK(a[i] && a[i]->activated && a[i]->best_price == 110 && a[i]->current_level == 107);
        CHECK(b[i] && b[i]->activated && b[i]->best_price == 112 && b[i]->current_level == 105);
    }
    // 107 hits only the first stop. One unit remains, so it is the
    // cancel group (rule 14), not loss of the opening, that ends the second.
    CHECK(!a[4] && !b[4]);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().handle() == early && fills.back().resolved_price == 107);
    CHECK(fills.back().closed_units == 1 && host.physical_position().signed_units == 1);
    const auto cancelled = events<no::CancelledEvent>(host);
    REQUIRE(cancelled.size() == 1);
    CHECK(cancelled.front().handle() == late && cancelled.front().reason == no::CancelReason::Group);
    CHECK(cancelled.front().cause && cancelled.front().cause->ordinal == fills.back().ordinal);

    // Reverse sooner instead. The first trail closes its unit at 104 - 3 = 101,
    // before the second one has started at 108. "A completed leg ends its
    // siblings" (native_toolkit.hpp), started or not, so 110 starts nothing
    // and the remaining unit stays.
    Host dip;
    dip.beginning = host.beginning;
    dip.calculation = host.calculation;
    a.clear();
    b.clear();
    run(dip, setup, {100, 104, 101, 110});
    completed(dip);
    REQUIRE(a.size() == 4 && b.size() == 4);
    // expectation corrected: the second trail works on and starts at 110 -> it
    // has ended at 101, because a program declares its group at the call and a
    // member needs no start (native_toolkit.hpp).
    CHECK(b[1] && !b[1]->activated);
    CHECK(!a[2] && !b[2] && !a[3] && !b[3]);
    const auto sooner = events<no::ExecutionAppliedEvent>(dip);
    REQUIRE(sooner.size() == 2);
    CHECK(sooner.back().handle() == early && sooner.back().resolved_price == 101);
    CHECK(dip.physical_position().signed_units == 1);
    const auto ended = events<no::CancelledEvent>(dip);
    REQUIRE(ended.size() == 1);
    CHECK(ended.front().handle() == late && ended.front().reason == no::CancelReason::Group);
    CHECK(ended.front().cause && ended.front().cause->ordinal == sooner.back().ordinal);
}

// Only a fill anchor can use zero as a placeholder for the arm price.
// Without an anchor it is the start, and a short's trail starts at or below it.
void absolute_zero_arm() {
    Host host;
    no::SubmitResult result;
    std::optional<NativeTrailState> state;
    host.beginning = [](Host& h) { put(h, tx(-1, "short")); };
    host.calculation = [&](Host& h) {
        auto request = reduce(1, "guard");
        request.trigger = no::Trail{2, 0.0};
        result = h.submit(request);
        if (result.handle) state = h.trail_state(*result.handle);
    };
    run(host, spec("absolute-zero-arm"), {100});
    completed(host);
    REQUIRE(host.calculations == 1 && host.physical_position().signed_units == -1);
    // expectation corrected: refused with InvalidTrigger -> taken, and it waits at
    // 100, because the level of an order is any finite number, below zero too
    // (docs/pages/native-engine.md, "Acceptance is not a fill").
    CHECK(result.status == no::SubmitStatus::Accepted && result.handle && !result.reason);
    CHECK(state && !state->activated);
}

// Rule 12a: at scale 100 the allowance is 0.0001 price steps.
void trail_start_near_tick() {
    namespace om = pineforge::order_machine;
    using om::Side;
    const auto start = [](double level, Side side, double tick, double scale) {
        const auto grid = om::fill_run_grid(tick, 1, scale, std::round(tick * scale));
        return om::on_tick({om::Price::Trail, level}, side, grid.tick, grid.prices).level;
    };
    CHECK(start(100.0000005, Side::Sell, 0.01, 100) == 100.00);
    CHECK(start(99.9999995, Side::Buy, 0.01, 100) == 100.00);
    // A three-step tick has the same price allowance. Only the farther
    // start moves to the next tick on each side.
    CHECK(start(99.000005, Side::Sell, 0.03, 100)
          == start(99.0000005, Side::Sell, 0.03, 100) + 0.03);
    CHECK(start(98.999995, Side::Buy, 0.03, 100)
          == start(98.9999995, Side::Buy, 0.03, 100) - 0.03);
    // At scale 1000 the same tick spans thirty steps and the near sell is outside.
    CHECK(start(99.0000005, Side::Sell, 0.03, 1000)
          == start(99.000005, Side::Sell, 0.03, 100));
}

// The trail starts at 103, on the way from 99 to 110. The program hears of the order
// at 105 there, and a running trail has seen the price at which that order trades. It
// has 110 from the high.
void callback_trail_has_seen_the_price_of_a_fill() {
    struct Book final : Host {
        no::RequestHandle first, trail;
        std::optional<NativeTrailState> crossing;
        void on_native_run_begin() override {
            first = put(*this, {no::Transact{1}, "first", "", no::Stop{102}});
            put(*this, {no::Transact{1}, "later", "", no::Stop{105}});
        }
        void on_native_print_end(const NativeDecisionContext&) override {
            const auto point = current_execution_point();
            REQUIRE(point);
            if (point->price == 102) {
                auto order = reduce(1, "trailing");
                order.owner = no::BindOpening{first, cycle()};
                order.trigger = no::Trail{20, 103};
                trail = put(*this, order);
            } else if (point->price == 105) {
                crossing = trail_state(trail);
            }
        }
    } host;
    const auto& crossing = host.crossing;
    std::optional<NativeTrailState> close;
    host.calculation = [&](Host& h) { close = h.trail_state(host.trail); };
    REQUIRE(host.configure_native(spec("trail-at-halt")).status == NativeSetupStatus::Applied);
    const Bar bar{100, 110, 99, 108, 1, T};
    host.run(&bar, 1);
    completed(host);
    REQUIRE(crossing && crossing->activated);
    // expectation corrected: 103 and 83 -> 105 and 105 - 20 = 85, because "best_price
    // is the best print since the start" (native_host.hpp), and the program stands at
    // 105. The fill at a crossing was no look for the trails.
    CHECK(crossing->best_price == 105 && crossing->current_level == 85);
    REQUIRE(close && close->activated);
    CHECK(close->best_price == 110 && close->current_level == 90);
}

// The program sells a part at an opening and reads its trail in that notice. "With `order_rules.trail_meets_at_best` an
// opening and a print move them behind the orders there" (docs/pages/native-engine.md). So the best price is still the
// 100 from before, and without the word it is the 110 of this opening. `fills_told_at_next_price` speaks of "the fills
// on the way of a bar" (native_run_spec.hpp), so it changes nothing at an opening.
void a_notice_at_an_opening() {
    for (const bool behind : {true, false}) for (const bool later : {true, false}) {
        Host host;
        no::RequestHandle trail;
        std::optional<NativeTrailState> heard, closed;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(3, "entry"));
            if (h.calculations == 2) {
                auto follows = reduce(2, "trail");
                follows.trigger = no::Trail{5};
                trail = put(h, follows);
            }
            if (h.calculations == 3) put(h, reduce(1, "part"));
            if (h.calculations == 4) closed = h.trail_state(trail);
        };
        host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
            if (fill.request().label == "part") heard = h.trail_state(trail);
        };
        auto setup = spec("a notice at an opening");
        setup.price_tick = 1;
        setup.close_execution = NativeCloseExecution::NextEligiblePoint;
        setup.order_rules.trail_meets_at_best = behind;
        setup.order_rules.fills_told_at_next_price = later;
        run(host, setup, {100, 100, 100, 110});
        completed(host);
        REQUIRE(heard && closed);
        CHECK(heard->activated && heard->best_price == (behind ? 100 : 110));
        CHECK(heard->current_level == heard->best_price - 5);
        CHECK(closed->best_price == 110);
    }
}

}  // namespace

int main() {
    test("absolute zero arm", absolute_zero_arm);
    test("callback trail has seen the price of a fill", callback_trail_has_seen_the_price_of_a_fill);
    test("a notice at an opening", a_notice_at_an_opening);
    test("trail state at open and after retrace",
         observes_activation_best_level_and_ordinal);
    test("grouped children of one opening trail independently", grouped_opening_trails);
    test("trail starts within and beyond the tick allowance", trail_start_near_tick);
    std::printf("L5k native trail state: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
