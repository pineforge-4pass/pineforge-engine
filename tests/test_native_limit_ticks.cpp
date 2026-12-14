#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {

constexpr double tick = 0.25;
constexpr double level = 100.0;

// Rules 1 and 13. A quarter tick past the first tick still counts as
// just one. The next bar reaches the second tick and books the limit.
void penetration_on_the_path() {
    for (double side : {1.0, -1.0}) {
        auto config = spec("limit-path");
        config.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
        config.grid_rounding = NativeGridRounding::Directional;
        config.price_tick = tick;
        config.limit_fill_penetration_ticks = 2;
        const double away = level + side * tick;
        const double short_of_target = level - side * 1.25 * tick;
        const double target = level - side * config.limit_fill_penetration_ticks * tick;
        const Bar bars[] = {
            {away, std::max(away, short_of_target), std::min(away, short_of_target),
             away, 1, T},
            {away, std::max(away, target), std::min(away, target), away, 1, T + 60000},
        };
        Host host;
        host.beginning = [side](Host& h) {
            auto request = tx(side);
            request.trigger = no::Limit{level};
            put(h, request);
        };
        REQUIRE(host.configure_native(config).status == NativeSetupStatus::Applied);
        host.run(bars, 2);
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        CHECK(fills.front().cursor.point.interval_index == 1);
        CHECK(fills.front().resolved_price == level);
    }
}

}  // namespace

int main() {
    test("limit distance on the path", penetration_on_the_path);
    return failures ? 1 : 0;
}
