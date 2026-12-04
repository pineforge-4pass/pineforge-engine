#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <optional>

namespace {
using namespace pineforge;

constexpr int kCallBar = 2;
constexpr double kPointValue = 50.0;

class FuturesShort final : public source::PineStrategyHost {
public:
    FuturesShort(double commission_percent, int slippage) {
        attach_pine_execution_adapter();
        set_syminfo_type("futures");
        set_syminfo_pointvalue(kPointValue);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        // Leave enough equity to carry the short through the flat bar with either cost.
        config.initial_capital = 100'200.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 99.99;
        config.margin_short = 100.0;
        config.process_orders_on_close = true;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = commission_percent;
        config.slippage = slippage;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("S", false);
        if (pine_bar_index() == kCallBar - 1) {
            held_before = signed_position_size();
            level = native_liquidation_price().value_or(0.0);
        }
    }

    double held_before = 0.0;
    double level = 0.0;
    std::optional<double> first_exit_fee;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        // Trade::commission includes the entry fee; this ticket belongs only to the exit.
        if (event.first_trade_index == 0 && event.closed_trade_count != 0)
            first_exit_fee = event.current_ticket;
    }
};

struct Row {
    const char* name;
    double open;
    double commission_percent;
    int slippage;
    bool opens_past_level;
    double fill;
};

bool check(const Row& row) {
    const std::array<Bar, 4> bars{{
        {1000, 1000, 1000, 1000, 1,   900'000},
        {1000, 1000, 1000, 1000, 1, 1'800'000},
        {row.open, 1015, 995, 999, 1, 2'700'000},
        {995, 995, 995, 995, 1, 3'600'000},
    }};
    FuturesShort book(row.commission_percent, row.slippage);
    book.run(bars.data(), static_cast<int>(bars.size()));
    const bool level_in_range = row.opens_past_level
        ? (0.0 < book.level && book.level < row.open)
        : (row.open < book.level && book.level < bars[kCallBar].high);
    if (!book.last_error().empty() || !(book.held_before < 0.0) || !level_in_range
        || book.trade_count() == 0) {
        std::printf("%s NOT COMPARED: expected a short, %s, a closed trade and no error; "
                    "got position %g, level %g (open %g, high %g), %d trades, error '%s'\n",
                    row.name, row.opens_past_level ? "level below open" : "level between open and high",
                    book.held_before, book.level, row.open, bars[kCallBar].high,
                    book.trade_count(), book.last_error().c_str());
        return false;
    }

    const Trade call = book.get_trade(0);
    if (call.is_long || call.exit_comment != "Margin call" || call.exit_bar_index != kCallBar
        || call.exit_price != row.fill) {
        std::printf("%s FAIL: expected short Margin call on bar %d at %g; "
                    "got %s '%s' on bar %d at %.17g (qty %g)\n",
                    row.name, kCallBar, row.fill, call.is_long ? "long" : "short",
                    call.exit_comment.c_str(), call.exit_bar_index, call.exit_price, call.qty);
        return false;
    }
    if (row.commission_percent == 0.0 && row.slippage == 0) {
        std::printf("%s PASS: bar %d at %g (qty %g)\n",
                    row.name, call.exit_bar_index, call.exit_price, call.qty);
        return true;
    }
    if (!book.first_exit_fee) {
        std::printf("%s NOT COMPARED: expected an exit fee for bar %d at %g (qty %g); got no ticket\n",
                    row.name, call.exit_bar_index, call.exit_price, call.qty);
        return false;
    }
    const double expected_fee = (row.commission_percent / 100.0) * row.fill * call.qty * kPointValue;
    const double fee = *book.first_exit_fee;
    const bool fee_ok = row.slippage != 0 ? fee == 0.0 : std::abs(fee - expected_fee) <= 1e-10;
    std::printf("%s %s: bar %d at %g (qty %g); expected exit fee %.17g, got %.17g\n",
                row.name, fee_ok ? "PASS" : "FAIL", call.exit_bar_index,
                call.exit_price, call.qty, expected_fee, fee);
    return fee_ok;
}
} // namespace

int main() {
    constexpr Row rows[] = {
        // High: measured on TradingView with owned scripts (2026-12-05).
        {"high", 998, 0.0, 0, false, 1015},
        // Gap open and separate exit fee: measured on TradingView with owned scripts (2026-12-05).
        {"open with commission", 1006, 0.1, 0, true, 1006},
        // High and separate exit fee: measured on TradingView with owned scripts (2026-12-05).
        {"high with commission", 998, 0.1, 0, false, 1015},
        // High plus one tick, no fee: measured on TradingView with owned scripts (2026-12-05).
        {"high with slippage", 998, 0.0, 1, false, 1016},
    };
    int failed = 0;
    for (const Row& row : rows) {
        if (!check(row)) ++failed;
    }
    return failed == 0 ? 0 : 1;
}
