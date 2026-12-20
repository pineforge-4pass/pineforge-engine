// A29 native-route twin: a real resting stop continues through the native path.
#include "l8d_twin_support.hpp"

#include <cmath>
#include <cstdio>
#include <string>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #expr); } } while (0)

class Probe final : public source::L4dPineHost {
public:
    using BacktestEngine::open_trade_entry_id;
    Probe() { configure_pine_strategy(fixed_config()); }
    PositionSide side() const {
        return physical_position().signed_units > 0.0 ? PositionSide::LONG
            : (physical_position().signed_units < 0.0 ? PositionSide::SHORT
                                                       : PositionSide::FLAT);
    }
    double qty() const { return physical_position().signed_units; }
    std::size_t open_lot_count() const { return physical_position().lot_count; }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true, missing, 105.0, 1.0);
    }
};

// The legacy dual-stop probe's configuration (percent-of-equity 100 sizing,
// a stop long and a stop short placed on the first bar), driven through the
// public host commands; the position is read from physical_position().
class DualStopProbe final : public source::L4dPineHost {
public:
    explicit DualStopProbe(double short_margin = 100.0) {
        source::PineStrategyConfig config = fixed_config(10'000.0, 100.0, 1);
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.margin_short = short_margin;
        configure_pine_strategy(config);
    }

    double long_stop = 110.0;
    double short_stop = 90.0;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("L", true, missing, long_stop, missing);
        strategy_entry("S", false, missing, short_stop, missing);
    }

    void set_lots(double step) { set_syminfo_metadata("qty_step", step); }
    PositionSide side() const {
        const double units = physical_position().signed_units;
        return units > 0.0 ? PositionSide::LONG
            : (units < 0.0 ? PositionSide::SHORT : PositionSide::FLAT);
    }
    double qty() const { return std::fabs(physical_position().signed_units); }
    double entry_price() const { return physical_position().average_price; }
};

Bar legacy_bar(std::int64_t timestamp, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, timestamp};
}

bool pending(DualStopProbe& probe, const char* id) {
    return l8d_test::find(l8d_test::pending_rows(&probe), id) != nullptr;
}

// O=100 is tied between H=111 and L=89, so the synthesized path is O->L->H->C.
void run_pair(DualStopProbe& probe) {
    const Bar bars[] = {
        legacy_bar(1'000, 100.0, 100.0, 100.0, 100.0),
        legacy_bar(2'000, 100.0, 111.0, 89.0, 100.0),
    };
    probe.run(bars, 2);
}

// The all-in short stop 90 is rejected at its call (11,111 > 10,000 at the
// signal close); only the long rests.
// expectation corrected: 90.90909090 -> 90.9090, because 10000 / 110
// cuts at the sixth digit, in the 0.0001 place.
constexpr double kLongUnits = 90.9090;

// Ported from tests/test_stop_decline_continue_path.cpp:180.
void test_rejected_all_in_short_leaves_later_stop_to_fill() {
    DualStopProbe probe;
    run_pair(probe);
    CHECK(probe.side() == PositionSide::LONG);
    CHECK(std::fabs(probe.entry_price() - 110.0) < 1e-9);
    CHECK(std::fabs(probe.qty() - kLongUnits) < 1e-9);
    CHECK(probe.trade_count() == 0);
    CHECK(!pending(probe, "S"));
}

// The buy-stop-leading orientation, whole shares, signal close 100: bar 1
// opens 106 through the buy stop 105, which is declined at the fill and
// dropped; the sell stop 99.5 is touched later on the path and fills at its
// level with its placement quantity.
// Ported from tests/test_stop_decline_continue_path.cpp:197.
void test_long_gap_decline_then_short_touch_fills() {
    // The close at 100 leaves equity of 9950, exactly the short requirement.
    DualStopProbe probe(99.5);
    probe.set_lots(1.0);
    probe.long_stop = 105.0;
    probe.short_stop = 99.5;
    const Bar bars[] = {
        legacy_bar(1'000, 100.0, 100.0, 100.0, 100.0),
        legacy_bar(2'000, 106.0, 107.0, 99.0, 100.0),
    };
    probe.run(bars, 2);
    CHECK(probe.side() == PositionSide::SHORT);
    CHECK(std::fabs(probe.entry_price() - 99.5) < 1e-9);
    CHECK(std::fabs(probe.qty() - 100.0) < 1e-9);
    CHECK(probe.trade_count() == 0);
    CHECK(!pending(probe, "L"));
}

// The accepted short opens first; the later long touch closes most of it.
// expectation corrected: 9.09090910 -> 9.091, because the second fill
// leaves 100 - 90.909 of the short.
// Ported from tests/test_stop_decline_continue_path.cpp:215.
void test_accepted_first_stop_preserves_existing_second_touch_result() {
    DualStopProbe probe;
    probe.short_stop = 100.0;  // at the close: market-at-next-open, qty*open == equity
    run_pair(probe);
    CHECK(probe.side() == PositionSide::SHORT);
    CHECK(std::fabs(probe.qty() - (100.0 - kLongUnits)) < 1e-9);
    CHECK(std::fabs(probe.entry_price() - 100.0) < 1e-9);
    CHECK(probe.trade_count() == 1);
}
} // namespace

int main() {
    test_rejected_all_in_short_leaves_later_stop_to_fill();
    test_long_gap_decline_then_short_touch_fills();
    test_accepted_first_stop_preserves_existing_second_touch_result();
    const Bar bars[] = {point(100, 0), {100, 110, 99, 106, 1, 60'000}, point(106, 120'000)};
    Probe probe; probe.run(bars, 3, "1", "1");
    CHECK(probe.side() == PositionSide::LONG);
    CHECK(probe.last_error().empty());
    CHECK(probe.qty() == 1.0);
    CHECK(probe.trade_count() == 0);
    CHECK(probe.open_lot_count() == 1);
    CHECK(probe.open_trade_entry_id(0) == "L");
    CHECK(strategy_pending_orders_len(&probe) == 0);
    return failures == 0 ? 0 : 1;
}
