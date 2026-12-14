#include "native_current_fixture.hpp"

#include <iomanip>
#include <initializer_list>
#include <iostream>
#include <optional>

namespace {
using namespace r4_test;

Bar bar(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1, T + index * 60'000};
}

bool fill(const char* name, NativeRunSpec config, double units, no::Trigger trigger,
          std::initializer_list<Bar> bars, int index, double price) {
    Host host;
    std::optional<no::RequestHandle> order;
    host.beginning = [&](Host& h) {
        auto request = tx(units);
        request.trigger = trigger;
        order = h.submit(request).handle;
    };
    const auto setup = host.configure_native(config);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << name << " NOT COMPARED: setup " << static_cast<int>(setup.status)
                  << " expected " << static_cast<int>(NativeSetupStatus::Applied) << '\n';
        return false;
    }
    host.run(bars.begin(), static_cast<int>(bars.size()));
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    if (!order || !host.last_error().empty() || host.native_state().kind != NativeLifecycleKind::Completed
        || fills.size() != 1) {
        std::cerr << name << " NOT COMPARED: accepted " << order.has_value() << "/1, error '"
                  << host.last_error() << "'/'', state " << static_cast<int>(host.native_state().kind)
                  << '/' << static_cast<int>(NativeLifecycleKind::Completed)
                  << ", fills " << fills.size() << "/1\n";
        return false;
    }
    const auto& got = fills.front();
    const double held = host.physical_position().signed_units;
    if (got.handle() == *order && got.interval_index() == index && got.resolved_price == price
        && held == units) return true;
    std::cerr << std::setprecision(17) << name << " FAIL: order " << got.handle().incarnation
              << '/' << order->incarnation << ", bar " << got.interval_index() << '/' << index
              << ", price " << got.resolved_price << '/' << price << ", held " << held
              << '/' << units << '\n';
    return false;
}
} // namespace

int main() {
    using namespace r4_test;
    int errors = 0;
    auto grid = spec("tick-prices");
    grid.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    grid.grid_rounding = NativeGridRounding::Directional;

    // Rule 1: a quarter tick cannot reach the next tick on either side.
    grid.price_tick = 1;
    errors += !fill("buy stop", grid, 1, no::Stop{11},
                    {bar(0, 10, 10.25, 10, 10), bar(1, 11, 11, 11, 11)}, 1, 11);
    errors += !fill("sell stop", grid, -1, no::Stop{9},
                    {bar(0, 10, 10, 9.75, 10), bar(1, 9, 9, 9, 9)}, 1, 9);
    auto through = grid;
    through.limit_fill_penetration_ticks = 1;
    errors += !fill("one tick through", through, 1, no::Limit{10},
                    {bar(0, 11, 11, 9.75, 11), bar(1, 11, 11, 9, 11)}, 1, 10);

    // Rules 1 and 12b: a start at 11.25 cannot place a stop two ticks
    // behind 12. A later high of 11.75 also leaves the stop below 10.
    const auto low = bar(1, 9, 9, 9, 9);
    errors += !fill("start print", grid, -1, no::Trail{2, 11},
                    {bar(0, 11.25, 11.25, 10, 10), low}, 1, 9);
    grid.grid_rounding = NativeGridRounding::HalfUp;
    errors += !fill("chart high", grid, -1, no::Trail{2, std::nullopt},
                    {bar(0, 11, 11.75, 10, 10), low}, 1, 9);
    // Rule 12b: on a crossing, 11.75 - 2 goes down to 9. For a buy
    // trail, 8.25 + 2 goes up to 11.
    errors += !fill("sell trail crossing", grid, -1, no::Trail{2, std::nullopt},
                    {bar(0, 11, 11.75, 9, 9)}, 0, 9);
    errors += !fill("buy trail crossing", grid, 1, no::Trail{2, std::nullopt},
                    {bar(0, 9, 11, 8.25, 11)}, 0, 11);
    return errors != 0;
}
