#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdio>

namespace {
using namespace pineforge;

constexpr int kCallBar = 2;

class FullEquityShort final : public source::PineStrategyHost {
public:
    explicit FullEquityShort(int slippage) {
        attach_pine_execution_adapter();
        set_syminfo_type("forex");
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        // Two whole units at 50, with enough equity to carry both on the flat bar.
        config.initial_capital = 103.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_short = 100.0;
        config.commission_value = 0.0;
        config.slippage = slippage;
        config.process_orders_on_close = true;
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
};

struct Row {
    const char* name;
    double open;
    int slippage;
    bool breaches_at_open;
    double fill;
};

bool check(const Row& row) {
    const std::array<Bar, 4> bars{{
        {50, 50, 50, 50, 1,   900'000},
        {50, 50, 50, 50, 1, 1'800'000},
        {row.open, 57, 46, 49, 1, 2'700'000},
        {46, 46, 46, 46, 1, 3'600'000},
    }};
    FullEquityShort book(row.slippage);
    book.run(bars.data(), static_cast<int>(bars.size()));
    const bool level_in_range = row.breaches_at_open
        ? (0 < book.level && book.level < row.open)
        : (row.open < book.level && book.level < bars[kCallBar].high);
    const int count = book.trade_count();
    if (!book.last_error().empty() || book.held_before != -2 || !level_in_range || count != 1) {
        std::printf("%s NOT COMPARED: expected -2 units, %s, one trade and no error; "
                    "got %g units, level %g (open %g, high %g), %d trades, error '%s'\n",
                    row.name, row.breaches_at_open ? "level below open" : "level between open and high",
                    book.held_before, book.level, row.open, bars[kCallBar].high,
                    count, book.last_error().c_str());
        return false;
    }

    const Trade call = book.get_trade(0);
    const double remaining = book.live_position_size();
    // The rows assert the fill price and the bar only: the quantity a margin
    // call buys back is not part of the measured rule, so it is printed, not checked.
    if (call.is_long || call.exit_comment != "Margin call" || call.exit_bar_index != kCallBar
        || call.exit_price != row.fill) {
        std::printf("%s FAIL: expected short Margin call on bar %d at %g; "
                    "got %s '%s' on bar %d at %.17g (qty %g, remaining %g)\n",
                    row.name, kCallBar, row.fill, call.is_long ? "long" : "short",
                    call.exit_comment.c_str(), call.exit_bar_index, call.exit_price, call.qty, remaining);
        return false;
    }
    return true;
}
} // namespace

int main() {
    constexpr Row rows[] = {
        // Open above the level: measured on TradingView with owned scripts (2026-12-03).
        {"open", 54, 0, true, 54},
        // Only the high breaches: measured on TradingView with owned scripts (2026-12-03).
        {"high", 48, 0, false, 57},
        // High plus one tick: measured on TradingView with owned scripts (2026-12-03).
        {"high with slippage", 48, 1, false, 58},
        // Open plus one tick: measured on TradingView with owned scripts (2026-12-03).
        {"open with slippage", 54, 1, true, 55},
    };
    int failed = 0;
    for (const Row& row : rows) {
        if (!check(row)) ++failed;
    }
    return failed == 0 ? 0 : 1;
}
