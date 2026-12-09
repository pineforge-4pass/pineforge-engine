// Issue 1528: a market long sent while a short is held, whose asked quantity
// costs more at the order bar's close than the equity there, closes the short
// only at its fill. No long opens and no margin call follows.
//
// Rule (TradingView, measured 2026-12-09 (run 102)): a market turn from short
// to long is judged at the order bar's close with
//   g = equity there - asked quantity x that close.
// g >= 0 opens the long in full; g < 0 closes the short only.
//
// Invented row: initial capital 1000, point value 1, commission 0, margin 100
// long and short, process_orders_on_close off. A short of 10 fills at 100. On
// a bar that closes at 90 the script asks for a long of 13: equity at that
// close is 1000 + 10 x (100 - 90) = 1100 and 13 x 90 = 1170, so g = -70. The
// order fills at the next open, 90: the 10 short units close there and the
// book is flat.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
int checks = 0;
int failures = 0;

#define CHECK(value) do {                                                       \
    ++checks;                                                                   \
    if (!(value)) { ++failures;                                                 \
        std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #value); }          \
} while (0)

bool near(double left, double right, double tolerance = 1e-9) {
    return std::abs(left - right) <= tolerance;
}

Bar bar(double open, double high, double low, double close, std::int64_t time) {
    return {open, high, low, close, 1.0, time};
}

class UnfundedMarketTurn final : public source::PineStrategyHost {
public:
    UnfundedMarketTurn() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        margin_call_enabled_ = true;
        syminfo_mintick_ = 0.01;
        qty_step_ = 1.0;
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false, kNaN, kNaN, 10.0);
        // The order bar closes at 90; the order fills at the next open, 90.
        if (pine_bar_index() == 2) strategy_entry("L", true, kNaN, kNaN, 13.0);
    }

    int margin_calls() const {
        int count = 0;
        for (int i = 0; i < trade_count(); ++i)
            if (get_trade(i).exit_comment == "Margin call") ++count;
        return count;
    }
    int long_trades() const {
        int count = 0;
        for (int i = 0; i < trade_count(); ++i)
            if (get_trade(i).is_long) ++count;
        return count;
    }
    double position() const { return live_position_size(); }
    double physical_units() const { return physical_position().signed_units; }
    bool first_is_long() const { return trade_count() > 0 && get_trade(0).is_long; }
    double first_qty() const { return trade_count() > 0 ? get_trade(0).qty : kNaN; }
    double first_exit_price() const {
        return trade_count() > 0 ? get_trade(0).exit_price : kNaN;
    }
    int first_entry_bar() const { return trade_count() > 0 ? get_trade(0).entry_bar_index : -1; }
    int first_exit_bar() const { return trade_count() > 0 ? get_trade(0).exit_bar_index : -1; }
};

void unfunded_market_long_turn_closes_the_short_only() {
    UnfundedMarketTurn strategy;
    const std::vector<Bar> bars = {
        bar(100, 100, 100, 100, 1000),
        bar(100, 100, 95, 95, 2000),
        bar(95, 95, 90, 90, 3000),
        bar(90, 90, 90, 90, 4000),
        bar(90, 90, 90, 90, 5000),
    };
    strategy.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(strategy.last_error().empty());
    // One closed trade: the whole short, closed by the turn's fill at 90.
    CHECK(strategy.trade_count() == 1);
    CHECK(!strategy.first_is_long());
    CHECK(near(strategy.first_qty(), 10.0));
    CHECK(near(strategy.first_exit_price(), 90.0));
    CHECK(strategy.first_entry_bar() == 1);
    CHECK(strategy.first_exit_bar() == 3);
    // No long opened, no margin call on the fill bar or after, flat book.
    CHECK(strategy.long_trades() == 0);
    CHECK(strategy.margin_calls() == 0);
    CHECK(near(strategy.position(), 0.0));
    CHECK(near(strategy.physical_units(), 0.0));
    CHECK(strategy.pending_order_count() == 0);
}

}  // namespace

int main() {
    unfunded_market_long_turn_closes_the_short_only();
    std::printf("issue 1528 unfunded market turn: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
