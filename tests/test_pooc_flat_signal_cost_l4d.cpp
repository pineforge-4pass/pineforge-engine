// A29 CHECK-parity native-route twin. Base body copied from ab9714be;
// rewrite only owner-private drives/reads while retaining literal checks.
#include "l4d_native_route_guard.hpp"
#include "oracle_fixture_config_shim.hpp"
#define PineStrategyHost L4dPineHost
#define PendingOrder L4dPendingOrder
#define pending_orders_ l4d_pending_rows()
#define OrderType L4dOrderType
#define ShortSeedCollisionRole L4dShortSeedRole
#define is_first_tick_ is_first_tick()
#define coof_fill_recalc_active_ l4d_coof_fill_recalc_active()
#define coof_cursor_is_bar_close_ l4d_coof_cursor_is_bar_close()

// Rounded signal-cost admission while flat, for orders that fill at the close of
// their signal. A child bracket has no live owner until its sole parent entry is
// admitted. The prices and the capital are made up.
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace pineforge;
namespace {
constexpr double qnan = std::numeric_limits<double>::quiet_NaN();
int passed = 0, failed = 0;
#define CHECK(x) do { if (x) ++passed; else { ++failed; std::printf("FAIL %d %s\n", __LINE__, #x); } } while (0)
bool near(double a, double b) { return std::abs(a - b) < 1e-8; }

class FlatClose : public pineforge::source::PineStrategyHost {
public:
    bool children, long_entry;
    double frozen = qnan;
    int pending_entry = -1;
    FlatClose(double capital, double step, double tick, bool brackets, bool is_long = true)
        : children(brackets), long_entry(is_long) {
        initial_capital_ = capital;
        default_qty_type_ = QtyType::PERCENT_OF_EQUITY;
        default_qty_value_ = 100.0;
        qty_step_ = step;
        syminfo_mintick_ = tick;
        syminfo_.pointvalue = 1.0;
        margin_long_ = margin_short_ = 100.0;
        commission_value_ = 0.0;
        slippage_ = 0;
        pyramiding_ = 0;
        process_orders_on_close_ = true;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            const char* id = long_entry ? "L" : "S";
            strategy_entry(id, long_entry);
            pending_entry = 0;
            for (const auto& order : pending_orders_) {
                if (order.id != id) continue;
                ++pending_entry;
                // Rule 18: from flat the whole transaction is the entry's default
                // size, made at the call, and the view shows it.
                // expectation corrected: NaN -> the frozen transaction units.
                const auto* transaction = order.pine_frozen_market_instruction.transaction();
                CHECK(transaction && order.qty == transaction->transaction_units);
                if (order.type == OrderType::MARKET && transaction)
                    frozen = transaction->transaction_units;
            }
            if (children) {
                strategy_exit("LX", "L", qnan, qnan, 1000.0, 1000.0);
                strategy_exit("SX", "S", qnan, qnan, 1000.0, 1000.0);
            }
        }
        if (bar_index_ == 1) strategy_close_all();
    }
    bool entered() const {
        for (const auto& trade : trades_) if (trade.entry_time == 1000) return true;
        return false;
    }
};

void test_terminal_close_cost_with_child_brackets() {
    // 8.33501 * 120000.25 = 1000203.2837525 rounds to 1000203.284, three millionths
    // more than the capital, which buys 8.33501, too. A thousandth less buys 8.335.
    // expectation corrected: the sizes and prices of the old bars -> those below,
    // because the prices are made up.
    const std::vector<Bar> bars = {
        {120100.00, 120200.00, 119900.00, 120000.25, 1, 1000},
        {120000.25, 120100.00, 119000.00, 119000.01, 1, 2000},
    };
    for (bool children : {false, true}) {
        for (bool is_long : {false, true}) {
            for (double extra : {-0.001, 0.0, 0.000002, 0.000004, 0.001}) {
                FlatClose engine(1000203.283997 + extra, 0.00001, 0.01, children, is_long);
                engine.run(bars.data(), static_cast<int>(bars.size()));
                const bool admitted = extra < 0.0 || extra >= 0.000004;
                // Derived from the rule; the old value had no TradingView reading.
                // From flat an unfunded entry has no closing part to keep.
                CHECK(engine.pending_entry == (admitted ? 1 : 0));
                if (admitted) CHECK(near(engine.frozen, extra < 0.0 ? 8.335 : 8.33501));
                else CHECK(std::isnan(engine.frozen));
                CHECK(engine.entered() == admitted);
            }
        }
    }
}

void test_close_cost_at_another_lot_and_price_scale() {
    // 340 * 3000.375 = 1020127.5, and both amounts of capital round to it.
    // expectation corrected: the sizes and prices of the old bars -> those below,
    // because the prices are made up.
    const std::vector<Bar> bars = {
        {3000.500, 3001.250, 2999.500, 3000.375, 1, 1000},
        {3000.100, 3001.000, 2999.000, 3000.500, 1, 2000},
    };
    for (double extra : {-0.0001, 0.0001}) {
        FlatClose engine(1020127.5 + extra, 0.01, 0.001, false);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        // Derived from the rule; the old value had no TradingView reading.
        // Only the positive offset covers the rounded cost.
        CHECK(engine.pending_entry == (extra > 0.0 ? 1 : 0));
        if (extra > 0.0) CHECK(near(engine.frozen, 340.0));
        else CHECK(std::isnan(engine.frozen));
        CHECK(engine.entered() == (extra > 0.0));
    }
    // The product of the doubles 340.58 and 3000.375 is 1021867.7174999999, so this
    // cost rounds down to 1021867.717. On paper it is 1021867.7175 and rounds up to
    // 1021867.718: the lot is admitted on both sides of that.
    for (double capital : {1021867.7179, 1021867.7181}) {
        FlatClose engine(capital, 0.01, 0.001, false);
        engine.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(near(engine.frozen, 340.58));
        CHECK(engine.entered());
    }
}
}

int main() {
    test_terminal_close_cost_with_child_brackets();
    test_close_cost_at_another_lot_and_price_scale();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}

#undef coof_cursor_is_bar_close_
#undef coof_fill_recalc_active_
#undef is_first_tick_
#undef ShortSeedCollisionRole
#undef OrderType
#undef pending_orders_
#undef PendingOrder
#undef PineStrategyHost
