#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr double kTick = 0.01;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();

// Single named constant for row 1 (long off-grid stop below the half-tick,
// S = 100.003 on a 0.01 tick): rounding UP yields 100.01 (10001 ticks);
// rounding DOWN or to NEAREST yields 100.00 (10000 ticks).
constexpr long long kRow1LongBelowHalfTickExpectedTicks = 10001;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

long long exact_ticks(double price, const char* label) {
    require(std::isfinite(price), std::string(label) + ": non-finite price");
    const long long ticks = std::llround(price / kTick);
    const double grid_price = static_cast<double>(ticks) * kTick;
    if (std::abs(price - grid_price) > 1e-9) {
        char diagnostic[200];
        std::snprintf(diagnostic, sizeof diagnostic,
            "%s: price %.12g is off the 0.01 tick grid (nearest %lld ticks = %.12g)",
            label, price, ticks, grid_price);
        require(false, diagnostic);
    }
    return ticks;
}

void require_exact_tick(double actual_price, long long expected_ticks, const char* label) {
    const long long actual_ticks = exact_ticks(actual_price, label);
    if (actual_ticks != expected_ticks) {
        char diagnostic[200];
        std::snprintf(diagnostic, sizeof diagnostic,
            "%s: expected %lld ticks (%.2f), actual %lld ticks (%.12g)",
            label, expected_ticks, static_cast<double>(expected_ticks) * kTick,
            actual_ticks, actual_price);
        require(false, diagnostic);
    }
}

class StopLimitProbe final : public source::PineStrategyHost {
public:
    StopLimitProbe(bool is_long, double stop_level, double limit_level,
                   int slippage, double protective_stop = kNa)
        : is_long_(is_long), stop_level_(stop_level), limit_level_(limit_level),
          protective_stop_(protective_stop) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.commission_value = 0;
        config.slippage = slippage;
        configure_pine_strategy(config);
        set_syminfo_mintick(kTick);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    void on_source_bar(const Bar&) override {
        const char* id = is_long_ ? "L" : "S";
        if (bar_index_ == 0) {
            strategy_entry(id, is_long_, limit_level_, stop_level_);
        }
        if (bar_index_ == 1 && signed_position_size() != 0.0) {
            if (std::isfinite(protective_stop_)) {
                strategy_exit("StopExit", id, kNa, protective_stop_);
            } else {
                strategy_close(id);
            }
        }
    }

    double remaining() const { return live_position_size(); }

    void replay(const std::vector<Bar>& input) {
        run(input.data(), static_cast<int>(input.size()), "60", "60", false);
        require(last_error().empty(), "run error: " + last_error());
        require(last_run_status() == 0, "run status must be successful");
    }

private:
    bool is_long_;
    double stop_level_;
    double limit_level_;
    double protective_stop_;
};

Trade run_single_trade(bool is_long, double stop_level, double limit_level,
                       int slippage, const std::vector<Bar>& input,
                       int expected_exit_bar, double protective_stop = kNa) {
    StopLimitProbe probe(is_long, stop_level, limit_level, slippage, protective_stop);
    probe.replay(input);
    require(probe.trade_count() == 1, "expected exactly one closed trade");
    require(probe.remaining() == 0.0, "expected a flat final book");
    const Trade trade = probe.get_trade(0);
    require(!trade.open_at_end, "expected a closed trade");
    require(trade.entry_bar_index == 1, "expected entry fill on bar 1");
    require(trade.exit_bar_index == expected_exit_bar, "unexpected exit bar");
    require(trade.qty == 1.0, "expected fixed unit quantity");
    return trade;
}

// The stop and the limit round in opposite directions. Neither path
// returns to the limit after it arms, so the order must still be live.
void check_waiting_limit(bool is_long, double stop, double limit, const std::vector<Bar>& bars) {
    for (int slippage : {0, 2}) {
        StopLimitProbe probe(is_long, stop, limit, slippage);
        probe.replay(bars);
        require(probe.report_trade_count() == 0, "expected no closed or open trade");
        require(probe.trade_count() == 0 && probe.remaining() == 0.0,
                "activation alone must not open or close a trade");
        pf_pending_order_v1_t order{};
        require(probe.pending_order_count() == 1
                    && probe.pending_intent_view().copy_v1(0, &order) == 0,
                "expected one working limit after activation");
        // main's value: activation keeps the original fixed default.
        // expectation corrected: 1 -> NaN, because neither price writes a quantity.
        require(order.stop_limit_activated && std::isnan(order.stop_price)
                    && order.is_long == is_long && std::isnan(order.qty),
                "the armed limit must still have no written quantity");
        double units = kNa;
        int close_only = -1, partition = -1;
        require(probe.probe_fill_qty(0, limit, &units, &close_only, &partition) == 0
                    && units == 1.0 && !close_only && partition == PF_FILL_QTY_PARTITION_AT_FILL,
                "the original unit must be waiting as an armed limit");
        require_exact_tick(order.limit_price, 10000, "working limit");
        require(is_long ? order.limit_price <= limit : order.limit_price >= limit,
                "working price exceeds the requested limit");
    }
}

std::vector<Bar> long_crossing_bars() {
    return {
        {99.50, 99.60, 99.40, 99.50, 100.0, 3600000LL},
        {99.50, 101.00, 99.50, 100.50, 100.0, 7200000LL},
        {100.50, 100.60, 100.40, 100.50, 100.0, 10800000LL},
    };
}

std::vector<Bar> long_with_protective_stop_bars() {
    return {
        {99.50, 99.60, 99.40, 99.50, 100.0, 3600000LL},
        {99.50, 101.00, 99.50, 100.50, 100.0, 7200000LL},
        {100.50, 100.50, 98.00, 98.50, 100.0, 10800000LL},
        {98.50, 98.50, 98.50, 98.50, 100.0, 14400000LL},
    };
}

std::vector<Bar> short_crossing_bars() {
    return {
        {100.50, 100.60, 100.40, 100.50, 100.0, 3600000LL},
        {100.50, 100.50, 99.00, 99.50, 100.0, 7200000LL},
        {99.50, 99.60, 99.40, 99.50, 100.0, 10800000LL},
    };
}

void row1_long_off_grid_below_half_tick() {
    std::printf("row1_long_off_grid_below_half_tick\n");
    const auto bars = long_crossing_bars();
    for (int slippage : {0, 2}) {
        const Trade trade = run_single_trade(true, 100.003, 100.05, slippage, bars, 2);
        require_exact_tick(trade.entry_price, kRow1LongBelowHalfTickExpectedTicks,
            slippage == 0 ? "row1 slip=0 entry" : "row1 slip=2 entry");
    }
}

void row1b_long_off_grid_above_half_tick() {
    std::printf("row1b_long_off_grid_above_half_tick\n");
    const auto bars = long_crossing_bars();
    for (int slippage : {0, 2}) {
        const Trade trade = run_single_trade(true, 100.007, 100.05, slippage, bars, 2);
        require_exact_tick(trade.entry_price, 10001,
            slippage == 0 ? "row1b slip=0 entry" : "row1b slip=2 entry");
    }
}

void row2_long_entry_unslipped_protective_stop_slipped_control() {
    std::printf("row2_long_entry_unslipped_protective_stop_slipped_control\n");
    constexpr double kExitStop = 99.00;
    constexpr long long kExitStopTicks = 9900;
    const auto bars = long_with_protective_stop_bars();
    const Trade s0 = run_single_trade(true, 100.003, 100.05, 0, bars, 2, kExitStop);
    const Trade s2 = run_single_trade(true, 100.003, 100.05, 2, bars, 2, kExitStop);
    const long long entry_s0_ticks = exact_ticks(s0.entry_price, "row2 slip=0 entry");
    const long long entry_s2_ticks = exact_ticks(s2.entry_price, "row2 slip=2 entry");
    require(entry_s0_ticks == entry_s2_ticks,
            "row2: stop-limit activation entry must be identical at slippage 0 and 2");
    require_exact_tick(s0.exit_price, kExitStopTicks, "row2 slip=0 protective stop exit");
    require_exact_tick(s2.exit_price, kExitStopTicks - 2, "row2 slip=2 protective stop exit");
}

void row3_short_off_grid_rounds_down() {
    std::printf("row3_short_off_grid_rounds_down\n");
    // Evidence: a TradingView run of a stop-limit strategy, tick 0.01, limit 1.0
    // beyond the stop, no slippage (sell stops: 1798.118 -> 1798.11,
    // 1792.972 -> 1792.97). A sell stop-limit activation fills at the first
    // tick at or below the raw stop, unslipped.
    // Hand derivation (tick 0.01, limit 1.0 below stop):
    // - Above the half-tick: S = 99.997, L = 98.997 -> 99.997 / 0.01 = 9999.7,
    //   floor(9999.7) = 9999 ticks = 99.99 (>= 98.997).
    // - Below the half-tick: S = 99.993, L = 98.993 -> 99.993 / 0.01 = 9999.3,
    //   floor(9999.3) = 9999 ticks = 99.99 (>= 98.993).
    // Both slippage 0 and 2 book 9999 ticks (99.99).
    struct ShortOffGridCase {
        double stop;
        double limit;
        const char* label_s0;
        const char* label_s2;
    };
    const ShortOffGridCase cases[] = {
        {99.997, 98.997, "row3 above-half slip=0 short entry", "row3 above-half slip=2 short entry"},
        {99.993, 98.993, "row3 below-half slip=0 short entry", "row3 below-half slip=2 short entry"},
    };
    const auto bars = short_crossing_bars();
    for (const auto& c : cases) {
        for (int slippage : {0, 2}) {
            const Trade trade = run_single_trade(false, c.stop, c.limit, slippage, bars, 2);
            require_exact_tick(trade.entry_price, 9999,
                slippage == 0 ? c.label_s0 : c.label_s2);
        }
    }
}

void row4_long_stop_and_limit_inside_one_tick_interval() {
    std::printf("row4_long_stop_and_limit_inside_one_tick_interval\n");
    // Derived from rule 13, not measured. The low comes before activation.
    // expectation corrected: buy at 100.00 -> no fill, because the stop
    // activates at 100.01 and price never returns to the 100.00 buy limit.
    check_waiting_limit(true, 100.003, 100.006, long_crossing_bars());
}

void row5_long_on_grid_stop_control() {
    std::printf("row5_long_on_grid_stop_control\n");
    const auto bars = long_crossing_bars();
    for (int slippage : {0, 2}) {
        const Trade trade = run_single_trade(true, 100.00, 100.05, slippage, bars, 2);
        require_exact_tick(trade.entry_price, 10000,
            slippage == 0 ? "row5 slip=0 entry" : "row5 slip=2 entry");
    }
}

void row6_short_on_grid_stop_control() {
    std::printf("row6_short_on_grid_stop_control\n");
    // Evidence: a TradingView run of a stop-limit strategy, tick 0.01, limit 1.0
    // beyond the stop, no slippage (sell stops: 1798.118 -> 1798.11,
    // 1792.972 -> 1792.97). A raw stop already on a tick fills at itself,
    // unslipped.
    // Hand derivation (tick 0.01):
    // - S = 100.00, L = 99.95 -> 100.00 / 0.01 = 10000.0 (exact tick),
    //   floor(10000.0) = 10000 ticks = 100.00 (>= 99.95).
    // Both slippage 0 and 2 book 10000 ticks (100.00).
    const auto bars = short_crossing_bars();
    for (int slippage : {0, 2}) {
        const Trade trade = run_single_trade(false, 100.00, 99.95, slippage, bars, 2);
        require_exact_tick(trade.entry_price, 10000,
            slippage == 0 ? "row6 slip=0 short entry" : "row6 slip=2 short entry");
    }
}

void row7_short_stop_and_limit_inside_one_tick_interval() {
    std::printf("row7_short_stop_and_limit_inside_one_tick_interval\n");
    // Derived from rule 13, not measured. The high comes before activation.
    // expectation corrected: sell at 100.00 -> no fill, because the stop
    // activates at 99.99 and price never returns to the 100.00 sell limit.
    check_waiting_limit(false, 99.997, 99.994, short_crossing_bars());
}
} // namespace

int main() {
    int failures = 0;
    const auto run_row = [&](const char* name, auto body) {
        try {
            body();
            std::printf("  PASS %s\n", name);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "  FAIL %s: %s\n", name, error.what());
            ++failures;
        }
    };
    run_row("row1_long_off_grid_below_half_tick", row1_long_off_grid_below_half_tick);
    run_row("row1b_long_off_grid_above_half_tick", row1b_long_off_grid_above_half_tick);
    run_row("row2_long_entry_unslipped_protective_stop_slipped_control",
            row2_long_entry_unslipped_protective_stop_slipped_control);
    run_row("row3_short_off_grid_rounds_down",
            row3_short_off_grid_rounds_down);
    run_row("row4_long_stop_and_limit_inside_one_tick_interval",
            row4_long_stop_and_limit_inside_one_tick_interval);
    run_row("row5_long_on_grid_stop_control", row5_long_on_grid_stop_control);
    run_row("row6_short_on_grid_stop_control", row6_short_on_grid_stop_control);
    run_row("row7_short_stop_and_limit_inside_one_tick_interval",
            row7_short_stop_and_limit_inside_one_tick_interval);
    return failures == 0 ? 0 : 1;
}
