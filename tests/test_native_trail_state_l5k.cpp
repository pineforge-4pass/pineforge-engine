// A35 pure-native witness for read-only trail-state observation.
// No generated source host or adapter participates.
#include "native_current_fixture.hpp"
#include <pineforge/order_machine.hpp>

#include <array>
#include <optional>
#include <type_traits>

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
}

// Rule 12a: at scale 100 the allowance is 0.0001 price steps.
void trail_start_near_tick() {
    namespace om = pineforge::order_machine;
    using om::Side;
    const auto start = [](double level, Side side, double tick, double scale) {
        const auto spacing = pineforge::internal::LevelSpacing::for_tick(tick, scale);
        return om::on_tick({om::Price::Trail, level}, side, tick, spacing.slack, spacing.unit).level;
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

// "All trails look at every halt (2c) and at the close once more after the calls."
// The order at 105 is a crossing, not a look. The trail starts at
// 103 and improves when the walk reaches the high.
void callback_trail_waits_for_a_halt() {
    Host host;
    no::RequestHandle trail;
    std::optional<NativeTrailState> crossing;
    std::optional<NativeTrailState> close;
    host.beginning = [](Host& h) {
        put(h, {no::Transact{1}, "first", "", no::Stop{102}});
        put(h, {no::Transact{1}, "later", "", no::Stop{105}});
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.request().label == "first") {
            auto order = reduce(1, "trailing");
            order.owner = no::BindOpening{fill.handle(), fill.cycle_after};
            order.trigger = no::Trail{20, 103};
            trail = put(h, order);
        } else {
            crossing = h.trail_state(trail);
        }
    };
    host.calculation = [&](Host& h) { close = h.trail_state(trail); };
    REQUIRE(host.configure_native(spec("trail-at-halt")).status == NativeSetupStatus::Applied);
    const Bar bar{100, 110, 99, 108, 1, T};
    host.run(&bar, 1);
    completed(host);
    REQUIRE(crossing && crossing->activated);
    CHECK(crossing->best_price == 103 && crossing->current_level == 83);
    REQUIRE(close && close->activated);
    CHECK(close->best_price == 110 && close->current_level == 90);
}

}  // namespace

int main() {
    test("callback trail waits for a halt", callback_trail_waits_for_a_halt);
    test("trail state at open and after retrace",
         observes_activation_best_level_and_ordinal);
    test("trail starts within and beyond the tick allowance", trail_start_near_tick);
    std::printf("L5k native trail state: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
