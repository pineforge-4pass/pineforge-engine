// The native host walks one sale: a sell stop-limit placed at the second
// bar's close, stop 106.75 and limit 106.25, on a 0.25 tick at depth 0.
#include "native_current_fixture.hpp"

#include <cstdio>

using namespace r4_test;

namespace {
constexpr double stop_price = 106.75;
constexpr double limit_price = 106.25;
const Bar bars[] = {
    {100, 100, 97.25, 98, 1, T},
    {98, 108, 97.25, 107.25, 1, T + 60'000},
    {107.25, 109, 106.25, 106.75, 1, T + 120'000},
};

void sale_at_leg_end() {
    Host host;
    auto settings = spec("stop-limit-leg-end");
    settings.price_tick = 0.25;
    settings.close_execution = NativeCloseExecution::NextEligiblePoint;
    host.calculation = [](Host& h) {
        if (h.calculations != 2) return;
        auto request = tx(-1, "sale");
        request.trigger = no::StopLimit{stop_price, limit_price};
        put(h, request);
    };
    REQUIRE(host.configure_native(settings).status == NativeSetupStatus::Applied);
    host.run(bars, 3);
    completed(host);

    const auto arms = events<no::ActivatedEvent>(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    std::printf("native depth 0, limit %.17g\nbar 2:", limit_price);
    for (const auto& row : host.native_events(0)) {
        if (!row.driver || row.driver->coordinate.interval_index != 2) continue;
        std::printf(" %.17g (phase %d)", row.driver->raw_price,
                    static_cast<int>(row.driver->coordinate.path_phase));
    }
    std::printf("\n");
    for (const auto& arm : arms)
        std::printf("armed at %.17g phase %d t=%.17g\n", arm.reached_price,
                    static_cast<int>(arm.cursor.point.path_phase), arm.cursor.t);
    for (const auto& fill : fills)
        std::printf("booking: stop=%.17g trigger=%.17g here=%.17g booked=%.17g phase %d t=%.17g branch=%s\n",
                    stop_price, limit_price, fill.raw_price, fill.resolved_price,
                    static_cast<int>(fill.cursor.point.path_phase), fill.cursor.t,
                    fill.resolved_price == limit_price ? "limit's own price" : "price here");

    REQUIRE(arms.size() == 1 && fills.size() == 1);
    CHECK(arms[0].reached_price == stop_price);
    CHECK(fills[0].interval_index() == 2);
    CHECK(fills[0].opened_units == -1);
    // Depth 0: the crossing at the stop is farther past the trigger, so it books the price here (docs/order-machine.md:489).
    CHECK(fills[0].raw_price == stop_price);
    CHECK(fills[0].resolved_price == stop_price);
    CHECK(host.physical_position().signed_units == -1);
}
} // namespace

int main() {
    test("native sale at the leg end", sale_at_leg_end);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
