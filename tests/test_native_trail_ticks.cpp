#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {

constexpr double tick = 0.25;
constexpr double anchor = 100.0;

void expect_exit(double units, double start, const Bar& next, unsigned slip, double price) {
    auto config = spec("trail-touch");
    config.price_tick = tick;
    config.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    config.slippage_ticks = slip;
    Host host;
    host.beginning = [units](Host& h) { put(h, tx(units)); };
    host.calculation = [start](Host& h) {
        if (h.calculations != 1) return;
        auto request = reduce(1, "trail");
        request.trigger = no::Trail{0, start};
        put(h, request);
    };
    const Bar bars[] = {{anchor, anchor, anchor, anchor, 1, T}, next};
    REQUIRE(host.configure_native(config).status == NativeSetupStatus::Applied);
    host.run(bars, 2);
    completed(host);
    REQUIRE(host.rows().size() == 1);
    CHECK(host.rows().back().exit_bar_index == 1);
    CHECK(host.rows().back().exit_price == price);
    CHECK(host.physical_position().signed_units == 0);
}

// Rules 2f and 12b. The open jumps past the start and is also the low.
void sell_at_open() {
    const double start = anchor + tick;
    const double open = start + tick;
    expect_exit(1, start, {open, open + 2 * tick, open, open + tick, 1, T + 60000},
                0, open);
}

// Rules 2f and 13. On the way down the buy stop trades at the start
// plus one tick of slippage, before the price reaches the low.
void buy_on_crossing() {
    const double start = anchor - 2 * tick;
    const double low = start - 2 * tick;
    expect_exit(-1, start, {anchor, anchor + tick, low, low + tick, 1, T + 60000},
                1, start + tick);
}

}  // namespace

int main() {
    test("sell trail at the open", sell_at_open);
    test("buy trail on the crossing", buy_on_crossing);
    return failures ? 1 : 0;
}
