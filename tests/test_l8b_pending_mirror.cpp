#include <pineforge/pineforge.h>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

// Refuses the POD getter's heap allocations: every replaceable form, one
// allocator.
#include "global_allocation_replacement.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>

using namespace pineforge;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;

#define CHECK(expression) do { ++checks; if (!(expression)) { \
    ++failures; std::fprintf(stderr, "FAIL %s:%d: %s\n", \
                             __FILE__, __LINE__, #expression); } } while (false)

class LifecycleMirrorRoute final : public source::PineStrategyHost {
public:
    LifecycleMirrorRoute() {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.pyramiding = 1;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true);
        if (bar_index_ != 1) return;
        strategy_exit("X", "L", kNaN, 90.0, 7.54, 1.0);
        // Read X while it protects L. The reversal puts that exit to sleep.
        const auto& view = pending_intent_view();
        for (int index = 0; index < view.size(); ++index) {
            pf_pending_order_v1_t candidate{};
            if (view.copy_v1(index, &candidate) == 0
                && std::strcmp(candidate.id, "X") == 0) {
                row_ = candidate;
                captured_ = true;
                break;
            }
        }
        strategy_entry("S", false);
    }

    bool captured() const noexcept { return captured_; }
    const pf_pending_order_v1_t& row() const noexcept { return row_; }

private:
    bool captured_ = false;
    pf_pending_order_v1_t row_{};
};

class SignalCloseMarginRoute final : public source::PineStrategyHost {
public:
    SignalCloseMarginRoute() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0751;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.margin_long = config.margin_short = 100.0;
        config.pyramiding = 1;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        qty_step_ = 0.01;
        syminfo_.pointvalue = 1.0;
        set_syminfo_mintick(0.00001);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0)
            strategy_entry("L", true, kNaN, kNaN, 800'000.06);
        if (bar_index_ == 1) {
            held_at_call = live_position_size();
            strategy_entry("S", false, kNaN, kNaN, kNaN, "REV");
        }
    }

    double held_at_call = kNaN;
};

class TargetedCloseRoute final : public source::PineStrategyHost {
public:
    TargetedCloseRoute() {
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("L", true, kNaN, kNaN, 1.0);
        if (bar_index_ == 1) strategy_close("L");
    }
};

void lifecycle_variant_projection() {
    LifecycleMirrorRoute route;
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 1'000},
        {100, 112, 99, 110, 1, 2'000},
        {111, 112, 100, 111, 1, 3'000},
        {111, 111, 111, 111, 1, 4'000},
    };
    route.run(bars, 4);
    CHECK(route.last_error().empty());
    CHECK(route.captured());
    if (!route.captured()) return;
    const auto& row = route.row();
    CHECK(std::strcmp(row.from_entry, "L") == 0 && row.is_long == 0);
    CHECK(row.qty == 100.0 && std::isnan(row.limit_price));
    // The trail has started by the close. Its stop is one tick below that close.
    CHECK(std::abs(row.stop_price - (bars[1].close - 0.01)) < 1e-9);
    CHECK(std::abs(row.trail_points - 7.54) < 1e-9 && row.trail_offset == 1.0);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-stop-trail filed
    CHECK(row.legs_suspension_present == 0U && row.legs_last_operation == 0U);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-stop-trail filed
    CHECK(row.legs_last_suspend_legs_count == 0U && row.legs_last_suspend_legs_item0 == UINT32_MAX
          && row.legs_last_suspend_legs_item1 == UINT32_MAX);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-stop-trail filed
    CHECK(row.legs_last_suspend_window_present == 0U && row.legs_last_suspend_window_excluded_event == 0U);
    CHECK(row.legs_last_cause_event == 0U);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-stop-trail filed
    CHECK(row.legs_last_suspend_retire_count == 0U && row.legs_last_suspend_retire_item0 == UINT32_MAX);
}

void signal_close_margin_projection() {
    SignalCloseMarginRoute route;
    // At the last close, 1.26, the held units are worth 1008000.0756, which
    // is 1008000.076 in ten digits, and the equity is 1008000.0757. It is
    // sized for as many units, but it doesn't cover a short of them.
    // expectation corrected: the sizes and prices of the old bars -> those below, because the prices are made up.
    const Bar bars[] = {
        {1.25, 1.25, 1.25, 1.25, 1, 1'000},
        {1.25, 1.27, 1.24, 1.26, 1, 2'000},
    };
    route.run(bars, 2);
    CHECK(route.last_error().empty());
    CHECK(route.pending_order_count() == 1);
    pf_pending_order_v1_t row{};
    CHECK(strategy_pending_order_get(&route, 0, &row, sizeof(row)) == 0);
    CHECK(std::strcmp(row.id, "S") == 0 && row.is_long == 0);
    CHECK(std::strcmp(row.comment, "REV") == 0);
    CHECK(std::isnan(row.limit_price) && std::isnan(row.stop_price));
    // Rule 18: the sell omits qty; its size is made at the call and covers
    // the pre-adjustment holding, so the view shows that transaction.
    // expectation corrected: NaN -> the held units (sbmt_tx_qty below).
    CHECK(row.qty == row.sbmt_tx_qty);
    CHECK(row.sbmt_tx_qty > 0.0 && std::abs(row.sbmt_tx_qty - route.held_at_call) < 1e-6);
    CHECK(row.pine_frozen_market_instruction_transaction_units == row.sbmt_tx_qty);
    // expectation corrected: 0 -> 1, because the sell covers the holding without opening a short.
    CHECK(row.affordability_close_only == 1U);
    CHECK(row.rounded_signal_cost_close_only == 0U);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-signal-close filed
    CHECK(row.signal_close_mc_bar == -1 && row.signal_close_mc_entry_incarnation == 0U);
    // Derived from the general path (no special case); no TradingView reading; probe P-LL-signal-close filed
    CHECK(row.signal_close_mc_fill_seq == 0U && std::isnan(row.signal_close_mc_remaining_qty));
}

void targeted_close_copy_is_allocation_free() {
    TargetedCloseRoute route;
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 1'000},
        {100, 100, 100, 100, 1, 2'000},
    };
    route.run(bars, 2);
    CHECK(route.last_error().empty());
    CHECK(route.pending_order_count() == 1);
    pf_pending_order_v1_t row{};
    const auto before = global_allocation::refused;
    global_allocation::refusing = true;
    const int status = strategy_pending_order_get(&route, 0, &row, sizeof(row));
    global_allocation::refusing = false;
    CHECK(status == 0);
    CHECK(global_allocation::refused == before);
    CHECK(std::strcmp(row.id, "Close entry(s) order strategy.close_0") == 0);
    CHECK(row.is_long == 0 && row.qty == 1.0);
    CHECK(std::strcmp(row.pine_frozen_market_instruction_target_id, "L") == 0);
}
} // namespace

int main() {
    lifecycle_variant_projection();
    signal_close_margin_projection();
    targeted_close_copy_is_allocation_free();
    std::printf("L8b pending mirror: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
