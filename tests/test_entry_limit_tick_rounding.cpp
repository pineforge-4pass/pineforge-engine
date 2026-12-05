// Issue #1302: a resting strategy.entry limit rests on the tick, a buy limit on
// the tick below its price and a sell limit on the tick above, and a default
// percent-of-equity entry is sized at placement on that rounded limit:
// qty = floor(percent x strategy.equity at placement / rounded limit) to the
// quantity step, whether the fill crosses the limit inside a bar or gaps past it.
#include "l4a_native_route_guard.hpp"

#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kStart = 1736208000000LL; // 00:00 UTC
constexpr double kUnset = std::numeric_limits<double>::quiet_NaN();

// Every row: tick 1, quantity step 1, point value 1, no commission or slippage,
// initial capital 100000, default quantity 50 % of equity, one entry placed on
// bar 0 while flat, so the money is 50000 at placement.
struct Row {
    const char* name;
    bool is_long;
    double limit;
    Bar bars[3];
    int fill_bar;
    double price, units;
};

Bar bar(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1, kStart + index * kMinute};
}

class Probe final : public source::PineStrategyHost {
public:
    explicit Probe(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 50;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", row_.is_long, row_.limit);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        if (event.opened_units == 0) return;
        ++fills;
        fill_bar = context.coordinate.interval_index;
        price = event.resolved_price;
        units = event.opened_units;
    }

    int fills = 0, fill_bar = -1;
    double price = kUnset, units = 0;

private:
    const Row& row_;
};

bool check_row(const Row& row) {
    Probe probe(row);
    probe.run(row.bars, 3, "1", "1");
    if (probe.last_run_status() != 0 || !probe.last_error().empty()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected status 0 and an empty error, got %d (%s)\n",
                     row.name, probe.last_run_status(), probe.last_error().c_str());
        return false;
    }
    const double units = row.is_long ? row.units : -row.units;
    const bool ok = probe.fills == 1 && probe.fill_bar == row.fill_bar && probe.price == row.price
        && probe.units == units;
    if (!ok) {
        std::fprintf(stderr, "%s FAIL %s: expected 1 fill on bar %d at %g for %g units; "
                     "got %d fills, bar %d, price %g, units %g\n", row.name, __FILE__,
                     row.fill_bar, row.price, units, probe.fills, probe.fill_bar, probe.price,
                     probe.units);
    }
    std::printf("%s %s\n", row.name, ok ? "PASS" : "FAIL");
    return ok;
}
} // namespace

int main() {
    // Measured on TradingView with owned scripts (2026-12-05).
    // A bar's path is O, the extreme nearer the open, the other extreme, C; a
    // print counts at its tick, floor(p + 0.5) at tick 1.
    const Row rows[] = {
        // Buy limit 100.6 rests at 100. Bar 1's low 100.55 reaches 100.6 but prints 101, above 100: no
        // fill. Bar 2 reaches 100 on H 103 -> L 99 and fills there: 50000 / 100 = 500 (the raw limit
        // would buy floor(50000 / 100.6) = 497).
        {"buy_off_tick_rests_at_floor_tick", true, 100.6,
         {bar(0, 106, 107, 105, 106), bar(1, 104, 105, 100.55, 102), bar(2, 102, 103, 99, 101)},
         2, 100, 500},
        // Sell limit 100.4 rests at 101. Bar 1's high 100.45 reaches 100.4 but prints 100, below 101: no
        // fill. Bar 2 reaches 101 on L 98 -> H 102 and fills there: floor(50000 / 101) = 495 (the raw
        // limit would sell floor(50000 / 100.4) = 498).
        {"sell_off_tick_rests_at_ceiling_tick", false, 100.4,
         {bar(0, 95, 96, 94, 95), bar(1, 97, 100.45, 96, 99), bar(2, 99, 102, 98, 100)},
         2, 101, 495},
        // A half-tick buy limit 100.5 rests at 100 and fills there on H 104 -> L 99: 500 units.
        {"buy_half_tick_fills_at_floor_tick", true, 100.5,
         {bar(0, 104, 105, 103, 104), bar(1, 103, 104, 99, 101), bar(2, 101, 102, 100, 101)},
         1, 100, 500},
        // A half-tick sell limit 100.5 rests at 101 and fills there on L 96 -> H 102: 495 units.
        {"sell_half_tick_fills_at_ceiling_tick", false, 100.5,
         {bar(0, 96, 97, 95, 96), bar(1, 97, 102, 96, 99), bar(2, 99, 100, 98, 99)},
         1, 101, 495},
        // Bar 1 opens at 95, past the buy limit's 100: the fill is the open, the size is still the
        // rounded limit's, 50000 / 100 = 500 (the open would buy floor(50000 / 95) = 526, the raw
        // limit 497).
        {"buy_gap_sized_on_rounded_limit", true, 100.6,
         {bar(0, 106, 107, 105, 106), bar(1, 95, 97, 93, 96), bar(2, 96, 97, 95, 96)},
         1, 95, 500},
        // Bar 1 opens at 105, past the sell limit's 101: the fill is the open, the size is still the
        // rounded limit's, floor(50000 / 101) = 495 (the open would sell floor(50000 / 105) = 476, the
        // raw limit 498).
        {"sell_gap_sized_on_rounded_limit", false, 100.4,
         {bar(0, 95, 96, 94, 95), bar(1, 105, 107, 104, 106), bar(2, 106, 107, 105, 106)},
         1, 105, 495},
    };
    int failures = 0;
    for (const auto& row : rows)
        if (!check_row(row)) ++failures;
    return failures == 0 ? 0 : 1;
}
