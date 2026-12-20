// The allow-entry checks of the risk rules the retired tests/test_engine_risk.cpp
// pinned: the direction lock and the maximum position size. The legacy file
// asked a protected engine predicate; this one sets the same limits through the
// adapter risk setters (include/pineforge/source/pine_adapter.hpp:1475-1479, the
// host's set_pine_risk_* forward to them) and places a real strategy.entry. An
// add at the cap must place no order, but a turn can close the holding and
// open on the other side (rule 22). The legacy halt-latch checks (:366,
// :375) read a protected engine member that no public entry shows: not ported.
#include <pineforge/source/pine_native_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

bool near(double actual, double expected) {
    return std::isfinite(actual) && std::abs(actual - expected) <= 1e-9;
}

Bar bar(std::int64_t timestamp, double price = 100.0, double volume = 1.0) {
    return {price, price, price, price, volume, timestamp};
}

SymInfo symbol(double step = 0.0) {
    SymInfo out;
    out.mintick = 0.01;
    out.pointvalue = 1.0;
    out.qty_step = step;
    out.timezone = "UTC";
    out.session = "24x7";
    return out;
}

void run(source::PineNativeHost& host) {
    const std::vector<Bar> bars = {bar(1'000), bar(2'000), bar(3'000), bar(4'000)};
    InputsMap inputs;
    const SymInfo info = symbol();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", inputs, info);
    CHECK(host.last_error().empty());
}

// One market entry from a flat book under a direction lock. The lock is the
// adapter's signed gate: positive keeps longs only, negative shorts only.
class DirectionLock final : public source::PineNativeHost {
public:
    DirectionLock(int direction, bool long_entry) : long_entry_(long_entry) {
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_pine_risk_direction(direction);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("probe", long_entry_);
        orders_after_call = pending_order_count();
    }

    int orders_after_call = -1;

private:
    bool long_entry_;
};

// A long position of `held` units is built first, then one more unit is entered
// on the side `entry_long` under a maximum position size of `limit`. The legacy
// position carried a quantity only, so both entry sides meet the same long book.
class PositionSizeGate final : public source::PineNativeHost {
public:
    PositionSizeGate(bool entry_long, double held, double limit)
        : entry_long_(entry_long), held_(held), limit_(limit) {
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_position_size(limit_);
        if (pine_bar_index() == 0) strategy_entry("held", true, kNaN, kNaN, held_);
        if (pine_bar_index() == 1) {
            strategy_entry("probe", entry_long_, kNaN, kNaN, 1.0);
            orders_after_call = pending_order_count();
        }
    }

    int orders_after_call = -1;

private:
    bool entry_long_;
    double held_;
    double limit_;
};

// ── 4. direction-lock gating (no halt latch involved) ────────────────────
// Ported from tests/test_engine_risk.cpp:360.
void test_direction_lock_long_only() {
    std::printf("test_direction_lock_long_only\n");
    DirectionLock longs(1, true);
    run(longs);
    CHECK(near(longs.physical_position().signed_units, 1.0));    // longs allowed
    CHECK(longs.trade_count() == 0);

    DirectionLock shorts(1, false);
    run(shorts);
    CHECK(shorts.orders_after_call == 0);                        // shorts blocked
    CHECK(near(shorts.physical_position().signed_units, 0.0));
    CHECK(shorts.physical_position().lot_count == 0);
    CHECK(shorts.trade_count() == 0);
}

// Ported from tests/test_engine_risk.cpp:369.
void test_direction_lock_short_only() {
    std::printf("test_direction_lock_short_only\n");
    DirectionLock longs(-1, true);
    run(longs);
    CHECK(longs.orders_after_call == 0);                         // longs blocked
    CHECK(near(longs.physical_position().signed_units, 0.0));
    CHECK(longs.physical_position().lot_count == 0);
    CHECK(longs.trade_count() == 0);

    DirectionLock shorts(-1, false);
    run(shorts);
    CHECK(near(shorts.physical_position().signed_units, -1.0));  // shorts allowed
    CHECK(shorts.trade_count() == 0);
}

// ── 5. max-position-size gate blocks adds at the cap ──────────────────────
// Ported from tests/test_engine_risk.cpp:379.
void test_max_position_size_gate() {
    std::printf("test_max_position_size_gate\n");
    // A cap of 5.0 and a position of 4.0: below the cap an entry is allowed.
    PositionSizeGate below(true, 4.0, 5.0);
    run(below);
    CHECK(near(below.physical_position().signed_units, 5.0));    // below cap
    CHECK(below.trade_count() == 0);

    // A position of 5.0: at the cap a long add is blocked.
    PositionSizeGate long_at_cap(true, 5.0, 5.0);
    run(long_at_cap);
    CHECK(long_at_cap.orders_after_call == 0);                   // at cap -> blocked
    CHECK(near(long_at_cap.physical_position().signed_units, 5.0));
    CHECK(long_at_cap.trade_count() == 0);

    PositionSizeGate short_at_cap(false, 5.0, 5.0);
    run(short_at_cap);
    // expectation corrected: (0, +5, 0) -> (1, -1, 1), because the cap
    // leaves room on the short side. One sell closes five and opens one
    // (rules 4 and 22, max_position_size).
    CHECK(short_at_cap.orders_after_call == 1);
    CHECK(near(short_at_cap.physical_position().signed_units, -1.0));
    CHECK(short_at_cap.trade_count() == 1);
}

}  // namespace

int main() {
    test_direction_lock_long_only();
    test_direction_lock_short_only();
    test_max_position_size_gate();
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed == 0 ? 0 : 1;
}
